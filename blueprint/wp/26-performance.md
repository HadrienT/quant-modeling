# WP 26 — Performance: a fast generic engine, then multilevel Monte-Carlo with QMC

| | |
|---|---|
| **Status** | In progress: tracking issue #217 holds the state and the next step. |
| **Depends on** | Scripting (WP 16: parser, visitors, bytecode), AAD (WP 17), GPU Monte-Carlo (WP 19: Philox, Sobol, Brownian bridge, logical blocks, bytecode on the device). All done |
| **Unlocks** | Removal of the hand-written Monte-Carlo engines (`src/engines/mc/{asian,barrier,lookback,basket,autocall,…}.cpp`); MLMC for every model with a discretisation bias (local vol, Heston, SLV, rough Bergomi); faster xVA scenarios (WP 23) |
| **Branches** | one per lot: `perf/p0-baseline`, `perf/p1-batched-interpreter`, … (§4–§10) |
| **Issues** | tracking #217; P0 #206, P1 #207 (P1c Sobol: #214), P2 #208, P3 #209, P4 #210, P5 #211, P6 #212 |
| **Starting point** | tag `v1-pedagogical` (`7d21573`, 2026-11-10): the code before this work package, kept as a reference, never maintained |
| **Main reading** | Giles, *Multilevel Monte Carlo path simulation*, Operations Research 56(3), 2008; Giles, *Multilevel Monte Carlo methods*, Acta Numerica 24, 2015; Giles & Szpruch, *Multilevel Monte Carlo methods for applications in finance*, 2012 ([arXiv:1212.1377](https://arxiv.org/abs/1212.1377), in `kbase`); Giles & Waterhouse, *Multilevel quasi-Monte Carlo path simulation*, Radon Series on Computational and Applied Mathematics 8, 2009 |
| **Implementation reading** | Savine & Andreasen, *Modern Computational Finance: Scripting for Derivatives and xVA*, Wiley 2021; Owen, *Scrambled net variance for integrals of smooth functions*, Annals of Statistics 25(4), 1997; Burley, *Practical Hash-based Owen Scrambling*, JCGT 9(4), 2020 (already in `utils/sobol.hpp`) |

Until now this repository was a teaching library. This work package turns it
into a fast one, without forking it: the generic engine becomes fast enough
to price every catalogue product, the hand-written Monte-Carlo engines are
retired one by one behind the registry, then multilevel Monte-Carlo, alone
and with randomised QMC, is built **once**, in the generic engine.

Every lot is judged on two numbers: the **measured** gain in time to reach a
given error, and the **proof** that the prices did not move. The method is the
`hpc-finance` skill (`.claude/skills/hpc-finance/`).

---

## Contents

1. [Decision: one code base, improved in place](#1-decision-one-code-base-improved-in-place)
2. [Where we start](#2-where-we-start)
3. [Rules for every lot](#3-rules-for-every-lot)
4. [P0 — Baseline and reference kernels](#4-p0--baseline-and-reference-kernels)
5. [P1 — Fast script execution](#5-p1--fast-script-execution)
6. [P2 — Model-aware primitives in the language](#6-p2--model-aware-primitives-in-the-language)
7. [P3 — Catalogue products as scripts](#7-p3--catalogue-products-as-scripts)
8. [P4 — Multilevel Monte-Carlo](#8-p4--multilevel-monte-carlo) (8.7: approximate random variables)
9. [P5 — Multilevel quasi-Monte Carlo](#9-p5--multilevel-quasi-monte-carlo)
10. [P6 — Multilevel on the GPU](#10-p6--multilevel-on-the-gpu)
11. [Results](#11-results)
12. [Risks and open decisions](#12-risks-and-open-decisions)

---

## 1. Decision: one code base, improved in place

Decided by the maintainer on 2026-11-10: **no V2 next to a V1**. The
pedagogical version is the tag `v1-pedagogical`; it can be checked out and
built at any time and is never maintained.

The registry already lets two implementations of the same (instrument, model,
engine) live side by side. Every migration follows the same pattern:

1. the new path (a script priced by the generic engine) is registered next to
   the old engine;
2. a cross-engine test requires both to agree within Monte-Carlo error
   (z-score below 4 over several seeds);
3. the benchmark of §11 shows the new path faster at equal error;
4. the registry's default route switches, and the old engine is **deleted** in
   the same pull request (blueprint rule: no dead duplicate).

## 2. Where we start

### 2.1 What each Monte-Carlo path does today

Inventory read from `src/engines/mc/` and `src/pricers/registry.cpp` on
2026-11-10.

| Product (model) | Generator | Variance reduction | Threads | GPU | Greeks |
|---|---|---|---|---|---|
| Vanilla (BS) | PCG32, Philox, Sobol | antithetic, stratification, importance sampling | 1 (logical blocks, CPU emulation of the GPU tree) | yes (`src/gpu/vanilla_bs.cu`) | pathwise |
| Asian (BS, local vol) | PCG32, Sobol | antithetic; geometric-Asian control (BS) | 1 | no | bump |
| Barrier (BS, local vol) | PCG32 | Brownian-bridge crossing test, conditional MC | 1 | no | bump, 9 simulations a path (P0: `compute_greeks = false` prices only) |
| Lookback (BS, local vol) | PCG32 | antithetic, extrema drawn on the bridge | 1 | no | bump |
| Basket (BS) | PCG32 | antithetic | 1 | no | bump, common numbers |
| Autocall, mountain, best-of, worst-of, dispersion, variance and volatility swaps (BS); quanto vanilla; caplet, cap/floor, bond option (short rate) | PCG32 | none | 1 | no | bump |
| **Script, generic engine** (`SimulationMCEngine`) | PCG32, Philox, Sobol + bridge, Owen | antithetic, generic controls, stratification, importance sampling (GHS drift), spot control | **1** for pricing (threads only for AAD: `simulation_engine_parallel_aad.hpp`) | yes, 2 V100 | AAD (CPU tape; GPU duals and per-path adjoint) |

All the depth is in the generic engine. The hand-written engines stayed at the
teaching stage. **No Monte-Carlo pricing uses more than one CPU thread**, on
any path: the server's 56 hardware threads only serve the AAD, the xVA and
the rough Bergomi surface pricer today.

The timeline architecture of Savine & Andreasen is already the generic
engine's: `ISimulatableProduct` (timeline, defline, payoffs),
`ISimulationModel` (merged timeline, `BrownianLayout`, `clone`),
`SimulationMCEngine`. Only `ScriptedProduct` and a demonstration Asian
(`instruments/equity/simulatable_asian.hpp`) implement the product side.

### 2.2 The cost of genericity, measured (P0)

From the v1 matrix (§11, `benchmarks/results/2026-11-11-f2a4a48.json`): time
to reach a relative standard error of 1e-3, one CPU thread.

**At equal technique (pseudo-random, antithetic), a path costs about the
same** in the script engine and in the hand-written ones, not several times
more as first estimated:

| Product | Hand-written | Script, PCG32 | Ratio |
|---|---|---|---|
| Up-and-out, 52 weekly dates (BS), price only | 5.64 s | 8.25 s | 1.46 |
| Up-and-out, 52 weekly dates (local vol), price only | 9.31 s | 12.2 s | 1.31 |
| Vanilla call (BS) | 0.085 s | 0.176 s | 2.1 |
| Worst-of call, 3 assets (BS) | 0.83 s | 1.42 s | 1.7 |
| Lookback, basket, Asian (hand-written timed with their Greeks) | | | 0.6 to 1.0 |

The first estimate (~4×, 2026-11-10) divided the barrier's time with Greeks
by its 9 simulations a path; the draws are shared, and the price alone costs
a quarter of the time with Greeks (5.64 s against 23.8 s), not a ninth.

**At equal error the script engine wins by one to three orders of
magnitude**, through Sobol + bridge (one CPU thread: 3.8× on the barriers,
28 to 130× on the Asians, lookbacks, basket and worst-of; upper bounds where
the first 16 384 points already reach the target) and the GPU (one V100 with
Sobol against one CPU thread with PCG32: 180× on the vanilla, 600 to 750× on
the path-dependent products).

**Against hand-written reference paths on the GPU** (`qm_gpu_reference_bench`,
the same products, Philox, antithetic): the script engine takes 2.0× (barrier
BS), 3.4× (barrier local vol), 4.5× (Asian BS) and 4.8× (Asian local vol) the
reference's time. This is the interpreter's cost that P1b removes.

**On the CPU the gaussians dominate a path.** The reference paths draw
Philox + Φ⁻¹, as the GPU does: on one thread they are *slower* than the
hand-written barrier (6.99 s against 5.64 s), which draws PCG32 +
Box-Muller. Sobol needs Φ⁻¹, so its cost is what P1 must make cheap on the
CPU.

**What P0 also found.** The hand-written local-vol barrier priced every model
at the flat vol σ_loc(S₀, 0), ignoring the Dupire surface (fixed in `f2a4a48`,
with a test that fails on the old engine). The script engine and the
reference paths agreed with each other (4.13, 4.14) and not with it (3.63):
the cross-engine comparison is the oracle P3 relies on. The qmharness base
holds 9 cases, all on the Black-Scholes vanilla: it could not have seen it.

Where the script engine's execution costs, what P1 attacks:

| Cost | Cause |
|---|---|
| Interpretation | each event's bytecode is decoded on every path (CPU), or dispatched through a large `switch` on the GPU: 12 to 15 cycles of `no_instruction` stall per issued instruction (WP 19 §9.1) |
| Materialised scenario | the model writes every sample of the defline, the product reads them back, through virtual calls (`generate_path`, `payoffs`); a hand-written loop keeps only its running state |
| Registers on the GPU | the interpreter's stack takes 128 registers a thread: 25 % occupancy (WP 19 §9.1, issue #130) |

What only hand-written code does today is product knowledge, not speed:
closed-form controls (geometric Asian), the bridge crossing probability
between two dates (it needs the model's volatility on the step), conditional
MC on a barrier. P2 brings them into the language.

## 3. Rules for every lot

- **Metric: time to reach a relative standard error** (1e-3 and 1e-4), not
  time a path: MLMC and QMC change the variance, not the cost of a path.
  Median of 5 runs, warm-up excluded, GPU memory used by other processes noted.
- **Reproducibility**: same seed, same bits, whatever the number of threads or
  GPUs (logical blocks). A change that reorders a floating-point sum says so
  and states its tolerance.
- **Oracle**: the old path stays until the new one matches it within error;
  the qmharness `qm_run` / `qm_compare` reports (golden prices, cross-engine,
  invariants, convergence slope, greeks, determinism) are run before and after.
- **Each lot fills its column of §11** and quotes its numbers in the pull
  request and the commit message.
- New tests are property tests where possible: complexity slopes in log-log,
  level variance decay, CPU = GPU, one card = two cards.

## 4. P0 — Baseline and reference kernels

Measure before changing anything.

- **`greeks = None` honoured by the hand-written engines**, so that their price
  alone can be timed (today the barrier engine always computes its bump
  greeks).
- **Benchmark matrix** `benchmarks/perf_matrix.cpp` → `qm_perf_bench`: every
  Monte-Carlo route of the registry (19 product × model pairs, §2.1), each in
  the configurations it supports: hand-written engine; script CPU (PCG32,
  Philox, Sobol + bridge, Owen), 1 and 16 threads; script GPU, 1 and 2 V100.
  Output: JSON in `benchmarks/results/<date>-<sha>.json` and the markdown
  table of §11. Product terms fixed in the file (the script library's
  examples where they exist).
- **Reference kernels** (`benchmarks/reference/`, never in the library):
  hand-written CPU loop and CUDA kernel for the daily barrier under local vol,
  the arithmetic Asian and the worst-of autocall. They are the ceiling the
  generic engine is measured against.
- **qmharness baseline**: one `full` run stored, the reference for every later
  `qm_compare`.

**Follow-up (2026-11-14): the worst-of autocall reference.** The third
reference kernel, left out of P0: `qm_reference::worst_of_autocall` (three
assets, 8 quarters, the script library's Phoenix terms) and the same product
as a script (`benchmarks/reference/reference_scripts.hpp`). One CPU thread,
Philox + antithetic, 100 000 pairs: script 247 ms against 102 ms hand-written
(2.4x, the highest ratio of the five cases: eight dates, so the per-event
overhead is not amortised over steps). One V100: the reference reaches 1e-3
in 0.9 ms; the compiled script runs 2 000 000 paths in 3.5 ms (9.0 ms
interpreted), the same bits.

Acceptance: `qm_perf_bench` reproduces its own numbers within 10 % on two runs;
§11's "v1" column is filled; the barrier's price-only time replaces the
estimate of §2.2.

## 5. P1 — Fast script execution

Goal: **the generic engine within 1.5× of the reference kernels** of P0, on CPU
and on GPU, with the same bits as today's interpreter.

### P1a — Batched interpreter on the CPU

The bytecode interpreter runs a batch of W paths (W = 8 or 16: two to four
AVX2 registers of four doubles; the server's Xeon E5-2680 v4 has no AVX-512)
per decoded instruction: one dispatch for W paths instead of one, and the
arithmetic vectorised across paths. Variables,
the stack and the scenario become structure-of-arrays of width W. Conditions
become masks (both branches evaluated, results blended), which is also what
the GPU does within a warp.

Same bits as the scalar interpreter: same operations, same order, per path.
Masked evaluation must not evaluate a branch's side effects for a masked-out
path (a `pays` statement, a variable assignment). Transcendentals (`exp`,
`log`, `erfc`) stay scalar libm calls unless the maintainer accepts the
ulp-level difference of a vector library (SLEEF), which would break the
same-bits rule: see the skill's `libraries.md`.

**Done (2026-11-11).** Measured first, by ablation (no profiler on the
server without root): on one thread, a unit of the daily Asian under BS (two
paths, ~256 dates) cost 31.0 µs -- 7.1 for its draws (Philox + Φ⁻¹), 13.3
for the model's steps, 10.6 for interpreting its events (21 ns an event).
The hand-written reference spends 19.6 µs in all: the draws and the model
already cost what it costs, the gap was the interpreter.

`scripting::run_event_batch` runs an event on kBatch = 8 paths per decoded
instruction: the stack and the variables lane-minor, each lane through the
scalar interpreter's operations (`std::max`, the scalar libm, `if` rather
than `+ 0` for masked lanes), so the same bits. A hard `if` is a mask over
the compiler's layout (JumpIfFalse a; then; Jump b; else; b:), each branch
skipped when no lane is in it. `Program::batchable()` admits hard ifs nested
at most 32 deep; fuzzy scripts, the tree evaluator and AAD stay path by path.
`ISimulatableProduct::batch_width / payoffs_batch` carry it to the engine;
`ScriptedProduct` implements them. In the engine, a logical block's samples
are computed first, a unit and its mirror side by side in a batch, and then
reduced in the serial order (`reduce_logical_blocks_filled`); Sobol batches
its points in sequence. Philox (plain, antithetic, stratified, importance
sampling) and Sobol, one thread or a pool; not with spot controls yet.
`PricingSettings::mc_batch = false` keeps the path-by-path engine as the
oracle: `tests/testScriptBatch.cpp` compares the two bit for bit on the
whole library (a mask removed from `Assign` makes 36 cases fail), CI runs
it.

Measured (`build/qm_script_cpu_bench`, one thread, Philox + antithetic,
100 000 units, against the reference paths at the same units):

| Product | Path by path | Batched | Reference | Batched / reference |
|---|---|---|---|---|
| Up-and-out, 52 weekly dates (BS) | 568 ms | 500 ms | 373 ms | **1.34** |
| Up-and-out (local vol) | 909 ms | 834 ms | 779 ms | **1.07** |
| Arithmetic Asian, ~256 dates (BS) | 3 096 ms | 2 420 ms | 1 953 ms | **1.24** |
| Arithmetic Asian (local vol) | 4 666 ms | 3 939 ms | 3 563 ms | **1.11** |

The interpretation share of the BS Asian goes from 10.6 to ~3.8 µs a unit.
**P1's goal is met on the CPU too**; the decision point below is settled
without compiling scripts to C++ (no compiler in the production image).

### P1b — Scripts compiled for the GPU

Approved by the maintainer on 2026-11-10, as is compiling scripts for the CPU
if P1a falls short (decision point below: what remains open is only how a
compiler gets into the production image).

The script's tree is turned into CUDA source (one straight-line function per
event), compiled at run time with NVRTC and cached by a hash of the script
and the model kind. The interpreter's `switch`, stack and register pressure
disappear. The interpreter stays as the fallback (NVRTC unavailable,
compilation failure) and as the oracle in tests.

- Compile with `--fmad=false`, like the interpreter's separate operations,
  so the bits match; measure what FMA contraction would gain and decide with
  the maintainer before allowing it (it changes the bits, not the accuracy).
- Compilation cost (expected tens to hundreds of milliseconds) is paid once per
  script; the API reprices the same scripts many times.
- AAD on the GPU (forward duals, per-path adjoint) gets the same treatment in
  a second step: generated code for the tangent and adjoint sweeps.

**Step 1 done (prices, 2026-11-11).** What was built, and what the
measurements changed in the design above:

- *Generator* (`scripting/cuda_codegen.*`, tested on the CPU by
  `tests/testScriptCudaCodegen.cpp`): from the bytecode, not the tree. The
  stack depth is static at every instruction, so each stack slot becomes a
  named local and each jump a `goto`; the source has no include and no user
  text (constants as hexadecimal literals). Events with the same statements
  share one `case`: a daily schedule is three bodies, not 252. (Since WP 27
  lot L1 the generator reads the script's IR, `scripting/ir_cuda.cpp`: the
  same operations, SSA values instead of stack slots, `if`s instead of
  `goto`s; the bytecode generator is gone.)
- *Linking, not compiling the kernel.* NVRTC has no standard library, and the
  kernel's headers use `<vector>`, `<string>`, `std::function`. So NVRTC
  compiles only the events, to LTO-IR; the kernel (`src/gpu/script_jit_kernel.cu`,
  the interpreter's kernel with `CompiledEvents` in place of the interpreter)
  is compiled by nvcc to LTO-IR at build time and embedded; **nvJitLink**
  links both with link-time optimisation, so the events are inlined.
  NVRTC and nvJitLink are linked statically (Debian's `nvidia-cuda-dev`,
  already in the image's build stage); the driver's functions come from
  `cudaGetDriverEntryPoint`, so the wheel does not link `libcuda.so`.
- *Specialisation.* The first version gained only 1.0–1.3×: `ncu` showed
  `no_instruction` at 9 of 16 cycles per instruction, the instruction cache
  thrashing on a 30 000-instruction kernel carrying every model and sampler.
  The generated source now also defines the request (model kind, assets,
  Sobol, stratification, importance sampling, antithetic) as `qm_spec_*`
  functions the kernel reads in place of its arguments; link-time
  optimisation drops the rest. Registers went from 128 to 60–70.
- *FMA.* With contraction on (nvcc's default, which the interpreter used),
  the specialised Heston kernel moved in the last bit: whether a multiply and
  an add fuse depends on how the optimiser sees the code. The script kernels
  are now built with `--fmad=false` on both sides (`script.cu`, the LTO-IR,
  NVRTC, nvJitLink `-fma=0`): the compiled script gives the interpreter's bits
  on every library script, crisp and fuzzy, on Black-Scholes, local vol,
  Heston and SLV, Philox and Sobol (`tests/gpu/testGpuScriptJit.cpp`). It
  costs 5–7 % on both paths and moves the GPU script results by an ulp
  against v1 (closer to the CPU, which does not fuse either).
- *Scope.* Prices without spot controls, which is the default; with spot
  controls, and for the duals and the adjoint, the interpreter runs and the
  diagnostics say so. `QM_SCRIPT_JIT=0` turns compilation off.
- *Cost.* 30–450 ms to compile a library script (NVRTC 75 %, link 25 %), then
  cached for the life of the process by its source.

Measured (`build-cuda/qm_script_jit_bench`, one V100, Philox + antithetic,
the reference's path counts; medians of five):

| Product | Interpreter | Compiled | Gain | Reference | Compiled / reference |
|---|---|---|---|---|---|
| Up-and-out, 52 weekly dates (BS) | 33.6 ms | 13.2 ms | 2.55× | 9.3 ms | 1.42 |
| Up-and-out, 52 weekly dates (local vol) | 39.1 ms | 16.7 ms | 2.34× | 11.6 ms | 1.44 |
| Arithmetic Asian, 252 dates (BS) | 65.3 ms | 35.1 ms | 1.86× | 22.3 ms | 1.57 |
| Arithmetic Asian, 252 dates (local vol) | 86.7 ms | 58.6 ms | 1.48× | 25.5 ms | 2.30 |

(The reference kernels are built with FMA on.) What remains is not the
script: at these path counts a launch has few logical blocks (Asian local
vol: 116 blocks of 256 threads for 80 SMs, 18 % of warps active), because a
thread runs its 16 units one after the other to keep the reduction tree.
Running the units in parallel and reducing them in the same order would keep
the bits; it is the next lever, for the interpreter as much as for compiled
scripts.

**Leads noted after P1b** (checklist in issue #207):

- *P1g, parallel units, same reduction*: the launch shape above. **Done**,
  see below.
- *P1h, explicit FMA* (**done**, see below): the script kernels stay `--fmad=false`, and the hot
  spots fuse where the source says so, through a `mul_add(a, b, c)` helper (a
  device `fma` for `double`; `a * b + c` on the host and for `Dual` and
  `aad::Number`) and a `horner(...)` built on it. For example
  `S *= exp(mul_add(vol_sqrt_dt, z, drift))` in the local-vol step, and
  Φ⁻¹'s polynomials as `horner(q, c1, ..., c6) / horner(q, d1, ..., d4, 1.0)`.
  About 20 lines added and 6–8 changed; the interpreter and the compiled
  scripts fuse at the same places, so the bit test stands. Profile first.
- *P1i, expensive functions* (**done**: AS 241 adopted, then CUDA's `normcdfinv` on the device, see below), after P1g and P1h, one at a time: Φ⁻¹ (Acklam
  plus a Halley step with an `erfc` and an `exp` on every draw: probably the
  largest single cost), the `exp` of each log-Euler step, the numeraire and
  discount `exp`s recomputed per event and per path though path-independent
  (a per-event table on the device keeps the bits), the `log`/`pow`/`sqrt`
  scripts write, and on the CPU the SLEEF decision. Changing Φ⁻¹'s
  algorithm changes the bits: the maintainer decides. P1h adds a lever: the
  script kernels are bound by the instruction cache, so a large body called
  from several places (an `erfc`, a model step) may gain more by being called
  than by being made cheaper.

### P1g — Parallel units, same reduction (added after P1b; done)

A logical block is 4 096 units on 256 threads; each thread ran its 16 units
in turn and added them as it went, which fixes the bits (ADR-G5) but leaves
a V100 under-occupied at the path counts that matter: about a million paths
is 116 to 280 blocks for 80 SMs.

Now two kernels (`src/gpu/logical_blocks.cuh`): `logical_units_kernel`, one
thread per unit, stores each unit's sample (a payoff, a control sample, a
dual); `logical_reduce_kernel` adds the stored samples in exactly the serial
kernel's order -- thread t, units t, t + 256, ... -- then the same warp tree
and warp order (`logical_block_reduce`, shared by both). Same additions,
same bits, sixteen times the threads in flight. It serves every script
request but the per-path adjoint (whose threads each accumulate a gradient
row over their 16 paths): plain, Sobol, stratified, spot controls, duals,
and the compiled scripts. The samples buffer is 4 096 samples per logical
block, the Sobol scratch 4 096 rows instead of 256; the launch size comes
from free memory as before. `ScriptGpuRequest::parallel_units = false` keeps
the serial kernel as the oracle: `tests/gpu/testGpuParallelUnits.cpp`
compares the two bit for bit (the GPU-vs-CPU tests compare to 1e-9 and could
not see a change of summation order; a deliberate swap of two samples in the
reduction makes it fail).

Measured (`qm_script_jit_bench`, as in P1b):

| Product | Interpreter, P1b → P1g | Compiled, P1b → P1g | Compiled / reference |
|---|---|---|---|
| Up-and-out, 52 weekly dates (BS) | 33.6 → 30.9 ms | 13.2 → 11.8 ms | 1.27 |
| Up-and-out (local vol) | 39.1 → 29.5 ms | 16.7 → 15.1 ms | 1.30 |
| Arithmetic Asian, 252 dates (BS) | 65.3 → 55.1 ms | 35.1 → 26.5 ms | 1.19 |
| Arithmetic Asian (local vol) | 86.7 → 57.6 ms | 58.6 → 32.1 ms | 1.26 |

**P1's GPU goal (within 1.5× of the reference) is met on all four.** At
eight times the paths the time grows linearly (barrier BS: 89 ms for 18 M
paths): the gain is at the path counts where the launch was short of
threads, and nothing is lost above.

### P1h — Explicit FMA, and Φ⁻¹ called rather than inlined (added after P1b; done)

The script kernels stay `--fmad=false` (P1b). `utils/fused.hpp` gives
`mul_add(a, b, c)` (an FMA on the device, `a * b + c` on the host) and
`horner(...)` built on it; Φ⁻¹'s polynomials and its Halley step use them.
On the host they are the expressions they replace: 54 CPU prices (three
models, PCG32, Philox, Sobol) are identical to 17 digits.

Measured at kernel level (`ncu`, clocks locked, one V100), changing one thing
at a time:

| Kernel | Base | Φ⁻¹ fused | Φ⁻¹ called, not fused | **Φ⁻¹ fused and called** | `--fmad=true` (ceiling of P1b) |
|---|---|---|---|---|---|
| Compiled, up-and-out BS | 12.09 ms | 11.39 | 11.00 | **10.42** | ~11.1 ¹ |
| Compiled, Asian local vol | 34.12 | 31.92 | 31.51 | **29.96** | ~30.3 ¹ |
| Interpreter, up-and-out BS | 29.29 | 29.26 | 25.62 | **27.00** | |
| Interpreter, Asian local vol | 61.30 | 62.86 | 57.16 | **60.21** | |

¹ from the end-to-end bench, not `ncu`.

What the measurements said:

- **The instruction cache, again.** Φ⁻¹, with its `erfc` and `exp`, was
  inlined at every draw site. Calling it instead (`QM_DEVICE_NOINLINE`, one
  copy of the code) gains 8–12 % on every script kernel by itself, more than
  automatic FMA did.
- **FMA on top** gains a further 5 % on the compiled scripts and costs 5 % on
  the interpreter. Fused and called beats the base on every kernel, and the
  compiled scripts serve prices by default: kept. Not fusing (called only)
  would keep v1's GPU bits and favour the interpreter (duals, controls,
  fallback); the measurements are here if that trade is ever preferred.
- **The model steps' multiply-adds** (BS, multi-asset, local vol, Heston)
  gained under 1 % on the compiled scripts and cost 3 % on the interpreter:
  not kept.
- Duals and the local-vol adjoint (`qm_gpu_risk_bench` kernels): within
  noise (−4 %, +6 %, −3 % on the duals; ±1 % on the adjoint).

End to end (`qm_script_jit_bench`, P1g → P1h): compiled 11.7 → 10.2 ms
(up-and-out BS), 15.0 → 12.7 (local vol), 26.6 → 23.9 (Asian BS), 32.0 →
28.2 (Asian local vol): **1.07–1.11× the hand-written reference paths**.
Compiled = interpreted bits on the whole library, as before.

### P1i — Expensive functions on the path (added after P1b; done)

Ablations first, to know what each function weighs (kernel time, `ncu`,
clocks locked, one V100, on P1h; the ablated code is never committed):

| Removed | Compiled, up-and-out BS | Compiled, Asian local vol | Interpreter, up-and-out BS | Interpreter, Asian local vol |
|---|---|---|---|---|
| The numeraire's `exp` per event | −7.6 % | −1 % | −5 % | −2 % |
| Φ⁻¹'s Halley step (`erfc` + `exp`) | **−37 %** | **−27 %** | −17 % | −16 % |

**Per-event tables (done, same bits).** `exp(r t)` for the numeraire and
`exp(-r (T - t))` for each `df()` do not depend on the path; script_path
computed them on every path at every event. `event_tables_kernel`
(`src/gpu/script.cu`) computes them once per request, with the same
expressions and the same device `exp`; prices read them
(`ScriptPathView::event_numeraire`, `event_disc`), the duals keep computing
them (they differentiate r). 48 GPU prices (eight scripts, BS, local vol,
Heston, Philox and Sobol) are identical to 17 digits. Compiled up-and-out
BS: 10.42 → 9.76 ms; the Asian local vol, without `df()` and dominated by its
local-vol step, does not move.

**Φ⁻¹: Wichura's AS 241, adopted by the maintainer on 2026-11-11.** The
rule of §12 allows another full-precision algorithm after a check against
high-precision values. Checked (`scripts/gen_inverse_normal_reference.py`:
45 289 points at 45+ digits with mpmath, from 1e-300 to 1 − 2⁻⁵³; a 7 374
point sample in `tests/data`):

| Algorithm | Region | Max error | Mean | Max relative |
|---|---|---|---|---|
| Acklam + Halley (before P1i) | \|x\| ≤ 3 | 36 225 ulp | 5.2 ulp | 6.2e-12 |
| Acklam + Halley (before P1i) | 3 < \|x\| ≤ 8.3 | 9.4 M ulp | 4.4 M ulp | **1.1e-9** |
| Acklam + Halley (before P1i) | \|x\| > 8.3 | 2 ulp | 0.4 ulp | 2.9e-16 |
| AS 241 | \|x\| ≤ 3 | 5 ulp | 0.8 ulp | 7.0e-16 |
| AS 241 | 3 < \|x\| ≤ 8.3 | 3 ulp | 0.7 ulp | 6.4e-16 |
| AS 241 | \|x\| > 8.3 | 6 ulp | 1.0 ulp | 7.5e-16 |

(The device versions, with their FMAs, measure the same.) **The current Φ⁻¹
is accurate to ~1e-9 only in its upper tail**: for p near 1 the Halley
correction `0.5 erfc(-x/√2) - p` subtracts two numbers close to 1 and
cancels, so the step adds nothing to Acklam's 1.15e-9; the lower tail is
fine. A defect, small on prices (about 0.13 % of the draws, at 1e-9), and
an asymmetry. AS 241 (`inverse_normal_cdf_as241`, transcription checked by
the paper's hash sums, accuracy pinned by
`InverseNormal.As241MatchesHighPrecisionReference`) is within a few ulps
everywhere, in one pass.

Its speed, measured before adoption by plugging it in place of the old Φ⁻¹:
compiled 9.76 → **6.23 ms** (up-and-out BS) and 29.95 → **21.64 ms** (Asian
local vol); interpreter 26.87 → 14.60 and 59.91 → 41.05. End to end the
compiled scripts would run at 7.1, 9.0, 16.3 and 20.8 ms on the four
products, under the hand-written reference paths (which use the same Φ⁻¹ and
would speed up as well).

Adopted: `inverse_normal_cdf` is AS 241, the Acklam + Halley code is gone.
What moved (the CPU's 54 reference prices of P1h): PCG32 none; Philox 13 of
18, by at most 5.3e-13 relative (7e-11 of a standard error: the old upper
tail's 1e-9 errors); Sobol 9 of 18, by at most 2.7e-15. The reference paths
share Φ⁻¹ and speed up too (`qm_gpu_reference_bench`: 9.3 → 6.0 ms, 11.6 →
7.5, 22.3 → 14.5, 25.5 → 15.9); against them the compiled scripts
(`qm_script_jit_bench`: 6.46, 8.84, 16.50, 20.59 ms) are at **1.08, 1.18,
1.14 and 1.29×**, P1's goal still met against a faster ceiling. CPU suite
1271/1271, GPU suite 61/61. Everything else that calls Φ⁻¹ (IRB capital,
SIMM, exposure quantiles) moves at the same level, towards the exact value.

**Closed (2026-11-24, #207).** What the list above left, checked against
the code the GPU runs today (the kernels generated from the IR, WP 27):

- Φ⁻¹: AS 241 on the host; on the device CUDA's `normcdfinv` since §14
  (12-27 % on the compiled scripts).
- `sqrt(dt)` and the drift per step: data of the step in the IR's paths
  (`src/scripting/ir_path.cpp`: Black-Scholes reads `drift` and
  `vol_sqrt_dt`, local vol, SLV and Heston read `dt` and `sqdt`), computed
  once per request. Only the bytecode interpreter, the fallback with
  `QM_SCRIPT_JIT=0`, still takes them per step under local vol, SLV and
  Heston; it is not the GPU's path, so it is left as is.
- The `exp` of each log-Euler step, and the `log` / `pow` / `sqrt` a script
  writes, depend on the path: no table removes them.
- SLEEF on the CPU: not taken, as the x86-64-v3 build was not (§14); the CPU
  is the backup since 2026-11-19.

What limits the GPU now is in the adjoint (§22 to §24, the FP64 dependency
chains of SLV's generated adjoint), a matter for the IR's code generator.

### P1c — Sobol, the default sampler, as fast and as good as it can be

Decided by the maintainer on 2026-11-10: **Sobol (randomised QMC with the
Brownian bridge) becomes the default sampler everywhere**, and is improved
until it is the best it can be, in speed and in variance.

**Where the default is set today.** Scripts priced through the API already
default to Sobol (`api/app/schemas.py`, the scripting page's
`VarianceReductionFields.tsx`; PR #120). Everything else still defaults to
pseudo-random: `PricingSettings::mc_sampler` (C++), `price_script`'s
`sampler="pseudo"` (binding, `src/module.cpp`), the dated Asian request
(`schemas.py`) and its preview (`DatedAsianPreview.tsx`), and the hand-written
engines, which only know PCG32. The switch:

- every layer above defaults to `sobol`, in the same pull request, with
  `web/openapi.json` and `schema.gen.ts` regenerated;
- the catalogue products get Sobol when they become scripts (P3); until then
  the hand-written engines stay pseudo-random and say so in their
  diagnostics;
- pseudo-random stays where Sobol brings nothing measurable or cannot apply,
  and the engine says which sampler it used and why (as the model choice is
  announced): models whose draws are not Brownian increments (jumps: Merton,
  Kou, Bates) until measured, and the dimensions beyond the generator's
  21 201 (padded with pseudo-random draws).

**Default switch done (2026-11-11, option (a) chosen by the maintainer:
every layer, C++ included).** `PricingSettings::mc_sampler`,
`price_script`, the dated Asian request and its preview default to Sobol.
The hand-written BS vanilla and Asian engines have a Sobol path and take
it; the others run pseudo-random and the registry's diagnostics say so
(`PricingRegistry::price`); a path of more draws than the generator's
21 201 dimensions runs pseudo-random with a note instead of failing. Jump
models keep Sobol: randomised QMC with a digital shift is unbiased for any
function of the uniforms (measured on Merton below); whether it gains there
is in #226. Pseudo-random noise had been hiding five things, which Sobol's
tighter errors showed in the CPU suite -- each checked against
pseudo-random at 4-16 M paths before deciding which side was wrong:

| Test | What it was | Done |
|---|---|---|
| Merton call against the closed form | **the test's formula**: Poisson weights of λ instead of λ(1+k) (0.34 % low) | fixed: 10.663048 against Sobol 10.662981 ± 0.000109 |
| Vasicek bond from the simulated integral | **a model bug**: Var[∫r \| r] subtracted Cov² instead of Cov²/Var[r] (4e-4 high at 7 years); the same in Schwartz-Smith's (χ, ξ) draw | fixed both; the Schwartz-Smith test's 5 % tolerance, which could not see its 4.6 %, is now 1 % |
| SLV against the local vol it was calibrated to | the calibration's own error, 4.4 % on a 90 put | tolerance at the measured error, #227 |
| LSM American call without dividends | the fitted rule exercises early, ~1 % low | tolerance at the measured loss, #228 |
| Turnbull-Wakeman arithmetic Asian | an approximation, 7.5e-4 off the exact price | tolerance allows it |

Four tests about pseudo-random itself (Philox, Sobol-vs-pseudo, the bridge's
convergence slope, the hard digital's bump noise) pin their sampler. The
vanilla convergence ladder of the site now falls at slope −0.86, not −1/2
(the page already says "faster than 1/√N").

**What the displayed error means.** With Sobol the standard error comes from
the dispersion of R = 16 independent replicates: 15 degrees of freedom, so the
error estimate itself is uncertain by about ±18 % (1/√(2·15)). Either R goes
to 32, or the interval uses the Student quantile; decided with the numbers of
P0, since a displayed figure must be defensible.

**Quality**, each measured with WP 19 §12's protocol (the 42 library scripts,
200 seeds, 95 % interval of the variance ratio) before it becomes a default:

- point counts: a Sobol net is balanced at N = 2^m points per replicate;
  check what the engine does with other path counts, round to a power of two
  if it does not;
- ~~path construction: Brownian bridge (today) against PCA of the Brownian
  increments (`etc/roadmap.md` Part II §1.1 lists it), and, for several factors, which
  factor's coarse coordinates take the first Sobol dimensions~~ **measured
  2026-11-18 (#226): the bridge stays.** `brownian_pca_matrix`
  (src/utils/brownian_pca.cpp) builds A = V Λ^{1/2} of the covariance
  min(t_i, t_j), its components by decreasing variance and its signs fixed.
  It sits behind the internal setting `mc_brownian_pca`, on the plain engine
  CPU and GPU, with the same bits. Tested: A Aᵀ = C to 1e-12, the components
  sorted, the GPU's flat path equal to the generic engine's, the prices
  unbiased.
  - Protocol `qm_gpu_paths_bench 200` (49 scripts, hard, 2^16 and 2^19
    points): PCA is worse in 27 of 98 comparisons, better in 7, and never
    better at both point counts. The geometric mean of the variance ratio
    is 0.82.
  - It loses most on the payoffs that depend on the terminal value, which
    the bridge's first coordinate fixes exactly and PCA spreads over its
    components: European, quanto, discount certificate and reverse
    convertible ×2.5, call spread ×2 to ×2.4.
  - The Asian flips with the point count: ×1.9 worse, then ×1.85 better.
  - Cost: 1.6x to 3.4x the bridge's time per run in the median, up to 18x
    on long daily grids (O(n²) a path).
  - The factor order was not measured separately: the bridge's and PCA's
    both interleave the factors, so that the first coordinates fix every
    factor's terminal value (or first component).
- ~~randomisation: digital shift (today's decision, WP 19 §12) against a true
  Owen scrambling, random bits per node of the tree, which the hash of
  Burley only approximates~~ **measured 2026-11-18 (#226): no change, the
  digital shift stays.** `owen_scramble_nested` (utils/sobol.hpp) flips each
  bit with a coin of its own node, (1 << k) | prefix, from a full-avalanche
  hash (internal setting `mc_sobol_owen_nested`, the plain engine CPU and
  GPU, the same bits; tested nested, a net, fair coins independent between
  siblings). Two findings:
  - Burley's hash passes the same sibling test (fair, 50 % agreement at
    levels 1 to 20), so its approximation is not visible pairwise.
  - Protocol of WP 19 §12 (`qm_gpu_owen_bench 200 nested shift|hash`), 49
    library scripts, hard and fuzzy, 2^16 and 2^19 points. The five with an
    exercise() are left out, since the GPU needs a fitted rule.
    - Against the hash, it is indistinguishable: 92 of 98 comparisons, 2
      better, 4 worse, chance at a 95 % interval; geometric mean of the
      variance ratio 0.99.
    - Against the shift, it has the hash's profile: 24 better, 69
      indistinguishable, 5 worse (reverse cliquet ×2.5, capital-protected
      note ×1.9, phoenix ×2.0); geometric mean 1.12. The verdict still
      flips with the point count for one product (capital-protected note,
      phoenix).

    So a true Owen scrambling is not what was missing. There is no rule
    a priori, and the decision of WP 19 §12 stands. The setting stays
    internal, for a later protocol;
- ~~discontinuous payoffs lose most of QMC's edge: P2's smoothed indicators and
  bridge survival probabilities are what gives it back (barriers, digitals,
  autocalls)~~ **measured 2026-11-18 (#226): no default changes.** The
  library's barriers are monitored at the closes, so the bridge survivals,
  which price a continuous barrier, would make them another product. The
  lever for the products as written is the smoothed indicator (`fuzzy`).
  Protocol `qm_gpu_discontinuous_bench 200`: pseudo-random and Sobol, hard
  and fuzzy, 49 scripts, 2^16 and 2^19 points, local vol / correlated
  Black-Scholes.
  - Sobol keeps its edge on the scripts with a hard spot threshold: the
    variance is 11x below pseudo-random's (geometric mean, 42
    comparisons), against 78x on the others. The threshold costs a factor
    7, not most of the edge; the worst case is the double no-touch at 1.4x.
  - Smoothing never helps a Sobol run (0 of 42 significantly better), and
    makes some worse (himalaya ×2, worst-of autocall ×5).
  - Its bias at the default eps is large on several multi-asset and
    autocall scripts, in standard errors of one hard run at 2^19 points:
    worst-of autocall −537, worst-of reverse convertible +60, himalaya
    −72, phoenix −6.
  - So `fuzzy` stays what it is for: a usable pathwise delta, off by
    default.

  **Follow-up, the same day: the smoothing width measured, and a bug
  fixed.**
  - **Bench.** `qm_gpu_fuzzy_eps_bench`: the 17 single-underlying scripts
    with a spot threshold, local vol, 2^16 points, 16 seeds, eps from 0.001
    to 3. eps is the ramp's half-width in the units of the compared
    expression: about 1 for a performance, about 100 for a spot.
  - **What it measures:** the price bias in errors of one hard run, and the
    adjoint delta's bias and noise against a central difference of the hard
    price on common draws.
  - **The bug.** It showed adjoint deltas at zero on the barriers, even
    smoothed. The cause is the flag pattern: the fuzzy `if` blends `alive`
    to 0.97, and the discrete test `alive = 1` stayed hard. Discrete
    conditions now interpolate between their domain's values (WP 16 §4.2,
    a departure from the book). Hard prices are unchanged, and the tree,
    bytecode and IR agree to the bit.
  - **After the fix**, a well-chosen eps brings the delta's error from
    50-100 % (nearly hard) down to 1-6 % on almost every product.
  - **Rule per product.** eps minimises the delta's error. One run
    (`# greeks: joint`) when the price moves by less than half an error at
    that eps, or at a smaller eps whose delta error stays within 1.5x (or
    +2 points). Otherwise two runs (`separate`): the price unsmoothed, the
    greeks from a second, smoothed run.
    - eps 0.3, joint: accumulator, corridor variance swap, range accrual,
      barrier reverse convertible, ladder call.
    - eps 3, separate: digital call and digital put. They were joint
      under the forward start; started today, smoothing moves the price by
      3.7 errors under Black-Scholes. eps 0.001, joint: reverse convertible.
    - eps 1, separate: athena and phoenix autocalls, bonus certificate,
      double no-touch, one-touch, down-and-in put, shark-fin, twin-win.
    - eps 3, separate: up-and-out call, double barrier call.
  - **Not covered.** The four multi-asset performance scripts (altiplano,
    himalaya, worst-of autocall, worst-of reverse convertible) have no
    delta to calibrate: their payoff does not depend on today's spot under
    correlated Black-Scholes. (Started today since, they do: measured and
    smoothed in § #721 below.)
  - **Plumbing.** The API applies the width to a library product's adjoint
    greeks unless the request sets `fuzzy` or `default_eps` itself
    (`pricing_service._price_library_script`). The response's diagnostics
    say which mode ran.
  - **Limit.** Measured under one local-vol surface at the default terms,
    on the delta: the vega keeps a smoothing bias of a few percent
    (up-and-out, 11 %). The widths were measured before the products
    started today (the follow-up below), on the forward-start scripts; the
    bench was rerun on the started ones (the next follow-up, #324).

  **Follow-up (2026-12-15, #376 and #324): the width relative to the
  initial level, measured on the products started today, the vega too.**
  - **The unit.** `# eps:` was absolute, in units of the spot, measured on
    a spot of about 100: `eps: 3` smoothed +- 0.4 % of SPY (718) and +- 15 %
    of a $20 stock. It is now a fraction of the product's initial level s0
    (`eps: 0.03` = +- 3 % of s0): every library script compares a spot to
    `level * s0`, so the headers became the former widths over 100 (0.3 ->
    0.003, 1 -> 0.01, 3 -> 0.03, the reverse convertible's 0.001 ->
    0.00001), and at s0 = 100 the widths are the former ones to the bit
    (prices, deltas and vegas at spot 100 bit-identical to before).
  - **Where s0 comes from.** The API multiplies: width = eps * s0, s0 the
    first date's fixing of a product started in the past, else the spot it
    is priced on, today's fixing of a product started today
    (`pricing_service._initial_level`, `product_templates.width`). The
    digitals' fallback greeks (`smoothed_last_step`, WP 27 §14.18) take the
    same width, written in full in the script.
  - **The kernel.** Of the issue's two options (the API computes the width;
    the script carries it), the first keeps the script language and the
    library files unchanged. But the width was an immediate of the IR's
    ramp (`Up`, `Tent`) and so a literal of the generated CUDA source: a
    width that moves with the spot every day would have compiled a new
    kernel per product, ticker and day, defeating the one kernel per
    product shape of WP 27 L1b and the warm-up. The ramp now reads its
    half-width from an operand: a `Param` when the terms are data (the
    library), a `Const` otherwise. Same operations, same bits (the IR,
    bytecode and tree tests unchanged; the codegen test
    `SmoothingWidthIsDataWithTheTerms` checks that the price and adjoint
    sources do not depend on the width).
  - **Bench.** `qm_gpu_fuzzy_eps_bench 16` now starts each script on the
    valuation date as `product_templates.start_on` does (a historical
    fixing there, so the delta is taken at fixed levels, as the site's),
    with the terms as data, smooths what the site smooths for each greeks
    mode (the comparisons; the knock-outs as their thresholds for
    `knock-out`; the coupon comparisons with the knock-outs conditioned for
    `knock-out-separate`; lastStepDigital as `smooth(spot() - K, eps s0)`
    for `last-step`), and measures the adjoint vega against a +- 1 vol
    point bump of the whole grid, its error from the run's replicates.
    Local vol (the earlier surface, its strikes in % of s0), 52 steps a
    year, Sobol, 2^16 points, 16 seeds; the references 2^18 points.
  - **Scale invariance.** At s0 = 20, 100 and 700, eps 1 %: every printed
    figure of the 18 products identical (price bias, delta and vega bias,
    noise, rmse; the reference deltas in proportion). The same relative
    width smooths the same share of the move whatever the level.
  - **Table** (2026-12-15, V100s shared with another agent's SLV benches:
    the numbers, not their time; a repeat of the 1 % column gave the same
    bits). Each cell: the price bias in errors of one hard run / the
    adjoint delta's rmse (bias and noise, % of the reference) / the
    adjoint vega's bias (% of the bumped vega).

| script (mode measured) | 0.1 % | 0.3 % | 1 % | 2 % | 3 % | 5 % |
|---|---|---|---|---|---|---|
| accumulator (joint) | -0.03 / 6.5% / 0.0% | -0.46 / 3.3% / 0.1% | -5.96 / 2.1% / 1.6% | -22.57 / 2.4% / 6.2% | -45.97 / 4.4% / 12.6% | -96.28 / 5.0% / 27.4% |
| athena-autocall (separate) | +2.10 / 15.9% / 3.2% | +6.36 / 8.0% / -1.3% | +21.49 / 4.5% / -3.2% | +43.87 / 3.2% / -6.3% | +67.14 / 2.7% / -9.7% | +116.41 / 2.8% / -16.8% |
| barrier-reverse-convertible (joint) | -0.05 / 9.0% / 1.7% | -0.43 / 5.0% / 0.2% | -4.72 / 3.2% / -1.2% | -15.70 / 5.7% / -3.4% | -29.98 / 9.8% / -5.8% | -63.30 / 18.5% / -10.2% |
| bonus-certificate (separate) | -0.05 / 5.0% / 3.3% | -0.41 / 2.9% / 2.5% | -4.18 / 1.8% / -0.2% | -14.20 / 3.3% / -1.5% | -27.03 / 5.3% / -2.0% | -57.08 / 10.2% / -3.2% |
| corridor-variance-swap (joint) | -0.04 / 1.5% / 0.1% | -0.20 / 0.9% / 0.1% | -1.83 / 0.5% / -0.0% | -7.12 / 0.4% / -0.1% | -15.98 / 0.4% / -0.2% | -44.37 / 0.5% / -0.6% |
| digital-call (last-step) | -0.26 / 6.4% / 0.2% | -0.32 / 3.4% / -0.0% | -0.37 / 1.3% / 0.0% | -0.46 / 0.6% / 0.5% | -0.85 / 0.4% / 1.1% | -2.11 / 0.8% / 3.3% |
| digital-put (last-step) | +0.26 / 6.4% / -0.2% | +0.32 / 3.4% / 0.0% | +0.37 / 1.3% / -0.0% | +0.46 / 0.6% / -0.5% | +0.85 / 0.4% / -1.1% | +2.11 / 0.8% / -3.3% |
| double-barrier-call (knock-out) | -0.08 / 20.9% / -2.2% | -1.12 / 10.9% / -1.1% | -11.94 / 7.5% / 0.6% | -38.42 / 9.0% / 3.5% | -70.75 / 13.2% / 6.2% | -143.42 / 27.7% / 11.8% |
| double-no-touch (knock-out) | -0.63 / 396.7% / -0.0% | -2.66 / 220.7% / 0.3% | -23.45 / 152.9% / 2.1% | -77.14 / 114.4% / 6.0% | -145.71 / 88.8% / 10.9% | -302.38 / 80.6% / 25.4% |
| down-and-in-put (separate) | +0.03 / 5.7% / -1.9% | +0.34 / 3.3% / -1.4% | +3.67 / 1.9% / 0.0% | +12.46 / 3.2% / 0.3% | +23.57 / 4.9% / 0.2% | +48.78 / 9.1% / -0.0% |
| ladder-call (joint) | -0.38 / 2.7% / -0.0% | +0.00 / 1.5% / 0.1% | +12.20 / 1.0% / -0.5% | +48.00 / 2.5% / -1.6% | +95.40 / 4.4% / -2.7% | +212.37 / 9.3% / -6.0% |
| one-touch (separate) | +0.04 / 5.5% / -0.5% | +0.67 / 3.4% / -0.5% | +7.68 / 2.3% / -0.4% | +26.13 / 4.0% / -1.4% | +50.06 / 7.3% / -2.0% | +107.19 / 14.1% / -4.6% |
| phoenix-autocall (knock-out-separate) | +0.01 / 2.6% / -0.5% | +0.02 / 1.8% / -0.3% | +0.03 / 1.4% / -0.3% | +0.10 / 1.4% / -0.3% | +0.20 / 1.3% / -0.2% | +0.41 / 1.3% / -0.2% |
| range-accrual (joint) | -0.02 / 7.4% / -0.0% | -0.30 / 5.4% / -0.0% | -3.50 / 4.0% / 0.2% | -14.16 / 3.3% / 0.7% | -32.00 / 3.6% / 1.5% | -89.27 / 6.5% / 4.2% |
| reverse-convertible (joint) | +0.03 / 0.1% / -0.0% | +0.25 / 0.1% / -0.0% | +2.75 / 0.1% / -0.0% | +10.97 / 0.1% / -0.1% | +24.66 / 0.1% / -0.3% | +68.15 / 0.1% / -0.8% |
| shark-fin (separate) | -0.05 / 12.3% / -2.3% | -0.52 / 7.2% / -0.5% | -5.26 / 4.4% / 5.1% | -16.84 / 5.2% / 13.2% | -30.41 / 7.6% / 22.8% | -57.92 / 11.7% / 42.8% |
| twin-win (separate) | -0.03 / 5.4% / 9.3% | -0.35 / 3.1% / 6.8% | -3.70 / 1.8% / -0.0% | -12.57 / 3.0% / -1.5% | -23.77 / 4.7% / -0.8% | -49.21 / 8.6% / 0.2% |
| up-and-out-call (knock-out) | -0.04 / 26.1% / -2.7% | -1.06 / 14.1% / -0.9% | -11.50 / 10.3% / 1.1% | -36.64 / 16.0% / 4.9% | -66.86 / 26.2% / 8.7% | -133.60 / 52.4% / 15.5% |

  - **Correction (2026-12-16, batch 13).** The "errors of one hard run"
    above are the sd of one 2^16-point run, about ten times the error the
    page shows under local vol, where multilevel Monte Carlo prices to a
    relative target (mlmc_rel_eps x price): for a cheap product the
    half-an-error rule is then far too loose. The down-and-in put, put to
    `joint` at 0.3 % by this table, priced +0.0074 (+0.37 %, 3.4 page
    errors per run, z = 10.5 over 12 seeds) above the exact 1.99382 of the
    qmharness case `prod_down-and-in-put_local_vol_flat`; unsmoothed,
    +0.00004. It is back to `separate` (eps 0.3 % kept for its greeks).
    The other `joint` products, against an unsmoothed run in page errors:
    accumulator -1.4, bonus certificate -0.5, barrier reverse convertible
    -0.4. Re-deriving the split in the page's error is #676. The
    accumulator, which misses the half-an-error rule in the page's error,
    is back to `separate` too (maintainer's decision, 2026-12-16).
  - **Rule** (unchanged, the vega added): eps minimises the delta's rmse
    among the widths whose vega bias is below 5 %; one run (`joint`) when
    the price moves by less than half an error at that width (the error
    the page reports, under every model it offers: #676, the follow-up
    below), or at a
    smaller one whose delta rmse stays within 1.5x (or +2 points) and whose
    vega bias stays below 5 %; otherwise `separate`. A width is kept when
    the optimum beats it by less than 0.2 point (the rmse's own noise).
    The `last-step`, `knock-out` and `knock-out-separate` modes are
    structural (their price is the unsmoothed run's): only the width is
    chosen.
  - **Sources** (searched in the corpus on 2026-12-15, maintainer's rule
    that tolerances rest on the literature where it covers them).
    - *The relative width* has a source: Savine (*Modern Computational
      Finance*, 2018, §6.3, the barrier option) sets the smoothing to "x %
      of the spot both ways", after his Fuzzy Logic talk (Global
      Derivatives 2016); Burgos and Giles (2011, §5.2) scale it with the
      level too, beta = sigma sqrt(h*) S_T.
    - *The bias threshold* has none. The papers describe the trade-off
      (bias of order eps, variance growing as eps shrinks: Fries 2018 §5.2,
      Scoleri, Bianchetti and Kucherenko 2026 App. A, Lakshtanov 2026 §1,
      Glasserman 2003 §7.2.3) and say eps must be tuned per product and per
      greek, but none states an acceptable bias. The 5 % vega line and the
      1.5x / +2 points delta band are therefore our own choice, kept as
      measured.
    - Two leads the literature opens, not taken here: a width scaled with
      the volatility as well as the level (Burgos-Giles' sigma sqrt(h*)),
      and unbiased greeks without smoothing by a boundary correction
      (Lakshtanov 2026, arXiv 2609.06137: pathwise term plus a jump term at
      each discontinuity, greeks within 0.1-4 % of references under GBM,
      Heston, Hull-White).
      The second was measured in §31 (#656): unbiased where the conditioned
      writings already are, biased by 16 to 88 % under Heston below Feller,
      where the widths run; the widths stay.
  - **Chosen** (before -> after, relative):
    - unchanged: accumulator, barrier reverse convertible, corridor
      variance swap, ladder call 0.3 % joint; athena autocall (5 % since § #743), one-touch,
      twin-win 1 % separate (twin-win's 0.3 % would be joint, but its vega
      bias is 6.8 % there); digital call and put 3 % last-step; double
      no-touch 1 % knock-out (0.5 % since #892, below; its delta is near zero, -5.1 +- 0.2 per 100
      of spot, so its relative delta error says nothing: chosen on the
      vega, 2.1 % biased at 1 %, 10.9 % at 3 %); phoenix 1 %
      knock-out-separate (3 % gives 1.3 % against 1.4 %: within the
      noise); reverse convertible 0.001 % joint (its payoff is continuous:
      0.1 % at every width).
    - up-and-out call: 3 % -> 1 % (knock-out). Delta rmse 26.2 % -> 10.3 %,
      vega bias 8.7 % -> 1.1 % (the 11 % the follow-up above left).
    - double barrier call: 3 % -> 1 % (knock-out). Delta rmse 13.2 % ->
      7.5 %, vega bias 6.2 % -> 0.6 %.
    - bonus certificate: 1 % separate -> 0.3 % joint (delta rmse 2.9 %
      against 1.8 % at 1 %, within +2 points; price -0.41 error; vega
      2.5 %): one run instead of two.
    - down-and-in put: 1 % separate -> 0.3 % joint (3.3 % against 1.9 %;
      price +0.34 error; vega -1.4 %): one run.
    - range accrual: 0.3 % joint -> 2 % separate (delta rmse 5.4 % ->
      3.3 %: 0.3 % is just outside 1.5x / +2 points of the optimum).
    - shark-fin: 1 % -> 0.3 % separate (1 %'s vega bias, 5.1 +- 0.9 %, is
      over the 5 % line by its error; delta rmse 4.4 % -> 7.2 %, vega rmse
      6.3 % either way). The Price page prices it as signed parts, whose
      knock-out is conditioned: the width serves only the models that
      cannot condition and Heston / SLV below Feller.
  - **Not measured yet** (#376's robustness list): the maturity (3 months,
    3 years), the barrier's distance and the terms' range, Heston and SLV
    with Feller broken for the digitals and the knock-outs (where these
    widths actually run), rough Bergomi on the CPU, and the live site's
    before / after on SPY and a low-priced ticker. The scripting page's
    `default_eps` stays absolute (a user's script compares what it wants;
    a relative option would need its s0, which only the library's scripts
    name). The rest is #642.

  **Follow-up (2026-12-16, #676 and #642): the joint criterion in the
  page's error; the widths across maturity, barrier distance and models.**
  - **The criterion's unit (#676).** The table above divides the price
    bias by the sd of one hard 2^16-point run. The page shows another
    error: the se `price_scripted_product` returns at the page's defaults,
    which under local vol is the multilevel run's (sized to
    mlmc_rel_eps = 0.2 % of the price, and below it on Sobol points), and
    under the other models the 50,000-path run's. The bench's unit was
    about ten times too large for a cheap knock-in, and other products
    move differently (a barrier reverse convertible's page error is
    0.005-0.014 % of its price, mostly fixed coupons). The rule is now
    measured where the page computes it: the smoothed (`joint`) run
    against the same request with `greeks_method='none'` (the price
    `separate` shows, the unsmoothed oracle), paired seeds, under every
    model the page offers (Black-Scholes, local vol, Heston, SLV, and
    'auto''s choice), in units of the joint run's own reported error.
    `qm_gpu_fuzzy_eps_bench` now prints the price bias in % of the price
    and says it is not the criterion. `api/tests/test_smoothing_joint_bias.py`
    checks every `joint` product against its oracle under Black-Scholes on
    the CPU (the CI's), and pins the list of `joint` products, so that a
    mode change has to pass it.
  - **Measured** (16 paired seeds through `price_scripted_product`, GPU,
    the page's request bodies of `page_requests.json`; a flat market:
    spot 100, r 3 %, q 1 %, flat 20 % local vol, Heston v0 = theta = 0.04,
    kappa 1.5, xi 0.8, rho -0.7, Feller broken as SPY's, SLV on leverage 1;
    and SPY's stored market of 2026-12-16, where 'auto' picks SLV but for
    the reverse convertible, local vol). Each cell: bias in page errors
    (its own se about 0.02-0.07 unless given; the corridor's local vol on
    SPY pairs poorly, 6.5 minutes a pair on shared GPUs, 4 seeds); bold,
    over half an error.

| product (0.3 %) | BS | LV | Heston | SLV | SPY: BS / LV / Heston / SLV (auto) |
|---|---|---|---|---|---|
| down-and-in put (forced joint, the check) | | +3.31 | | | |
| accumulator (forced joint, the check) | | -1.74 | | | |
| barrier reverse convertible | **-0.55** | -0.40 | -0.09 | -0.12 | **-0.52** / -0.10 / -0.08 / -0.07 |
| bonus certificate | **-1.00** | **-0.64** | parts (#380) | -0.09 | **-0.71** / -0.13 / parts / -0.18 (8 seeds) |
| ladder call | +0.00 | +0.09 | **+0.54** | **+0.53** | +0.05 / -0.36 / 0.48 / 0.45 |
| corridor variance swap | -0.15 | -0.19 | -0.01 | -0.01 | -0.10 / -0.10 +- 0.49 / -0.04 (4 seeds each) / -0.02 |
| reverse convertible (0.001 %) | 0 | 0 | 0 | 0 | 0 (LV, auto's choice for it) |

  - **Decision.** One mode per product, so `joint` must hold under every
    model the page offers. The barrier reverse convertible, the bonus
    certificate and the ladder call go to `separate` (the price from an
    unsmoothed run, the greeks from the smoothed one, at the same width);
    the corridor variance swap and the reverse convertible stay `joint`.
    The method reproduces batch 13's two cases (down-and-in put +3.3,
    accumulator -1.7, both already `separate`). Under Heston and SLV
    `separate` costs about what `joint` did (the price is the QE run in
    both, the greeks a second, Euler run); under local vol and
    Black-Scholes it adds one price-only run. Displayed prices move for
    the three products by their bias above (at most one page error),
    their greeks not.
  - **A side observation.** The page's reported error against the sd of
    the 16 seeds' prices: 1.0-1.4 (mean about 1.2 under Heston and SLV,
    1.36 for the accumulator under local vol). Sixteen seeds give that
    ratio about +-18 %; a dedicated check is #689.
  - **The widths' robustness (#642).** A sweep through
    `pricing_service.price_script`, as the site calls it: each script
    started on the valuation date and fixed there at s0 = 100 (a historical
    fixing, so the delta is taken at fixed levels, as the site's),
    smoothed as its mode smooths it (fuzzy comparisons for `separate`; the
    knock-outs as fuzzy thresholds for `knock-out`; lastStepDigital as
    `smooth(spot() - K, eps s0)` for `last-step`), the page's 50,000 paths
    (multilevel off, so that the runs pair), 8 seeds. Reference delta: the
    central difference of the hard price (conditioned knock-outs where the
    model conditions; thresholds under rough Bergomi) at s0 +- 1 %,
    200,000 paths, common seeds; under local vol the vega too (flat
    surface +- 1 vol point). The flat market above; SLV is not run apart
    (on leverage 1 it is Heston), rough Bergomi is H 0.1, eta 1.9,
    rho -0.9 on the CPU. Each cell: delta rmse (bias / one run's noise),
    % of the reference; the best width in bold.

| product (mode, width) | model | T | terms | ref delta | delta rmse at the three widths (bias / noise) | LV vega bias |
|---|---|---|---|---|---|---|
| down-and-in-put (separate, 0.3 %) | local_vol | 0.25 | strike 1, barrier 0.7 | -0.0033 | 0.1 %: 76.2 (-6.4 / 75.9); **0.3 %: 16.9 (+4.8 / 16.2)**; 1 %: 18.1 (-7.4 / 16.6) | +1.4 / -9.4 / +0.6 |
| down-and-in-put (separate, 0.3 %) | local_vol | 1 | strike 1, barrier 0.7 | -0.2207 | 0.1 %: 6.7 (-3.1 / 5.9); **0.3 %: 1.7 (+0.0 / 1.7)**; 1 %: 2.7 (-2.1 / 1.7) | +3.2 / -0.1 / +0.4 |
| down-and-in-put (separate, 0.3 %) | local_vol | 3 | strike 1, barrier 0.7 | -0.3542 | 0.1 %: 6.6 (+1.1 / 6.5); 0.3 %: 3.1 (-0.6 / 3.0); **1 %: 2.1 (-0.8 / 1.9)** | -0.7 / +0.9 / +0.0 |
| down-and-in-put (separate, 0.3 %) | local_vol | 1 | strike 1, barrier 0.6 | -0.0533 | 0.1 %: 12.2 (-5.9 / 10.6); **0.3 %: 7.8 (+0.1 / 7.8)**; 1 %: 9.6 (-7.7 / 5.6) | +6.0 / -0.2 / +6.2 |
| down-and-in-put (separate, 0.3 %) | local_vol | 1 | strike 1, barrier 0.85 | -0.4332 | 0.1 %: 2.3 (+1.3 / 1.9); 0.3 %: 1.5 (+0.5 / 1.4); **1 %: 1.3 (-0.3 / 1.2)** | -1.2 / -0.6 / -1.0 |
| down-and-in-put (separate, 0.3 %) | heston | 0.25 | strike 1, barrier 0.7 | -0.0623 | 0.1 %: 10.8 (+4.2 / 10.0); 0.3 %: 5.4 (+1.8 / 5.1); **1 %: 4.1 (-2.1 / 3.5)** |  |
| down-and-in-put (separate, 0.3 %) | heston | 1 | strike 1, barrier 0.7 | -0.1484 | 0.1 %: 4.8 (-0.3 / 4.8); 0.3 %: 4.3 (-1.8 / 3.9); **1 %: 3.0 (-2.0 / 2.2)** |  |
| down-and-in-put (separate, 0.3 %) | heston | 3 | strike 1, barrier 0.7 | -0.2011 | 0.1 %: 4.5 (-1.4 / 4.2); 0.3 %: 2.8 (-0.1 / 2.8); **1 %: 1.6 (-0.1 / 1.5)** |  |
| down-and-in-put (separate, 0.3 %) | heston | 1 | strike 1, barrier 0.6 | -0.0975 | 0.1 %: 17.8 (-5.1 / 17.0); 0.3 %: 6.5 (-0.8 / 6.4); **1 %: 3.1 (-2.5 / 1.8)** |  |
| down-and-in-put (separate, 0.3 %) | heston | 1 | strike 1, barrier 0.85 | -0.2406 | 0.1 %: 3.0 (-0.2 / 3.0); 0.3 %: 1.2 (+0.1 / 1.2); **1 %: 0.8 (-0.3 / 0.8)** |  |
| down-and-in-put (separate, 0.3 %) | rough_bergomi | 1 | strike 1, barrier 0.7 | -0.1643 | 0.1 %: 5.6 (+3.6 / 4.3); 0.3 %: 3.1 (+2.6 / 1.8); **1 %: 1.4 (+0.4 / 1.3)** |  |
| one-touch (separate, 1 %) | local_vol | 0.25 | level 0.8 | -0.5719 | 0.3 %: 6.4 (+0.6 / 6.3); **1 %: 6.2 (-5.3 / 3.2)**; 3 %: 51.2 (-51.2 / 2.1) | +0.0 / +3.5 / +34.6 |
| one-touch (separate, 1 %) | local_vol | 1 | level 0.8 | -1.9901 | 0.3 %: 4.8 (-4.2 / 2.4); **1 %: 3.7 (-3.2 / 1.7)**; 3 %: 10.8 (-10.8 / 1.2) | +4.1 / +0.7 / -1.9 |
| one-touch (separate, 1 %) | local_vol | 3 | level 0.8 | -1.6809 | 0.3 %: 5.2 (+0.3 / 5.2); **1 %: 3.0 (-0.4 / 2.9)**; 3 %: 4.7 (-4.5 / 1.5) | -0.8 / -2.4 / -7.5 |
| one-touch (separate, 1 %) | local_vol | 1 | level 0.7 | -0.7341 | **0.3 %: 1.1 (-0.4 / 1.0)**; 1 %: 3.7 (-3.1 / 2.0); 3 %: 23.1 (-23.0 / 2.0) | +0.2 / +1.2 / +12.6 |
| one-touch (separate, 1 %) | local_vol | 1 | level 0.9 | -3.2964 | 0.3 %: 2.8 (+0.5 / 2.8); **1 %: 1.6 (-0.4 / 1.5)**; 3 %: 4.8 (-4.7 / 0.9) | -0.9 / -4.0 / -17.6 |
| one-touch (separate, 1 %) | heston | 0.25 | level 0.8 | -0.7349 | 0.3 %: 4.8 (+0.1 / 4.8); **1 %: 3.6 (-2.9 / 2.2)**; 3 %: 20.3 (-20.1 / 2.6) |  |
| one-touch (separate, 1 %) | heston | 1 | level 0.8 | -1.0453 | 0.3 %: 3.9 (+2.5 / 3.0); **1 %: 3.1 (-1.7 / 2.6)**; 3 %: 13.7 (-13.4 / 2.3) |  |
| one-touch (separate, 1 %) | heston | 3 | level 0.8 | -1.1987 | **0.3 %: 2.4 (+0.3 / 2.4)**; 1 %: 2.4 (+0.4 / 2.4); 3 %: 8.6 (-8.4 / 2.0) |  |
| one-touch (separate, 1 %) | heston | 1 | level 0.7 | -0.4892 | 0.3 %: 7.3 (-3.1 / 6.6); **1 %: 5.0 (-3.2 / 3.8)**; 3 %: 12.2 (-11.7 / 3.4) |  |
| one-touch (separate, 1 %) | heston | 1 | level 0.9 | -2.5421 | 0.3 %: 4.3 (-2.3 / 3.6); **1 %: 4.1 (-3.9 / 1.3)**; 3 %: 18.9 (-18.9 / 1.2) |  |
| one-touch (separate, 1 %) | rough_bergomi | 1 | level 0.8 | -1.1775 | 0.3 %: 4.4 (-0.3 / 4.4); **1 %: 3.7 (-1.9 / 3.2)**; 3 %: 10.2 (-10.1 / 1.4) |  |
| up-and-out-call (knock-out, 1 %) | heston | 0.25 | strike 1, barrier 1.3 | 0.6598 | 0.3 %: 0.5 (+0.2 / 0.5); **1 %: 0.3 (+0.2 / 0.3)**; 3 %: 0.5 (-0.3 / 0.3) |  |
| up-and-out-call (knock-out, 1 %) | heston | 1 | strike 1, barrier 1.3 | 0.5581 | **0.3 %: 2.3 (+0.2 / 2.2)**; 1 %: 2.7 (-0.9 / 2.5); 3 %: 7.0 (-6.9 / 1.5) |  |
| up-and-out-call (knock-out, 1 %) | heston | 3 | strike 1, barrier 1.3 | -0.0859 | 0.3 %: 34.6 (-20.8 / 27.6); **1 %: 21.7 (-18.4 / 11.5)**; 3 %: 42.2 (-39.2 / 15.4) |  |
| up-and-out-call (knock-out, 1 %) | heston | 1 | strike 1, barrier 1.15 | -0.0103 | **0.3 %: 149.4 (+13.5 / 148.8)**; 1 %: 349.7 (-294.4 / 188.8); 3 %: 825.1 (-819.3 / 97.9) |  |
| up-and-out-call (knock-out, 1 %) | heston | 1 | strike 1, barrier 1.5 | 0.6908 | 0.3 %: 0.7 (-0.4 / 0.6); **1 %: 0.4 (-0.3 / 0.3)**; 3 %: 0.6 (-0.2 / 0.6) |  |
| up-and-out-call (knock-out, 1 %) | rough_bergomi | 1 | strike 1, barrier 1.3 | 0.5389 | 0.3 %: 3.0 (-0.3 / 3.0); **1 %: 2.5 (-1.7 / 1.8)**; 3 %: 11.2 (-11.2 / 0.8) |  |
| up-and-out-call (knock-out, 1 %) | rough_bergomi | 0.25 | strike 1, barrier 1.3 | 0.6527 | 0.3 %: 0.3 (+0.1 / 0.3); 1 %: 0.3 (+0.1 / 0.3); **3 %: 0.3 (+0.0 / 0.3)** |  |
| digital-call (last-step, 3 %) | heston | 0.25 | strike 1 | 4.3518 | 1 %: 1.6 (-1.2 / 1.2); **3 %: 1.1 (+1.0 / 0.4)**; 5 %: 3.6 (+3.6 / 0.2) |  |
| digital-call (last-step, 3 %) | heston | 1 | strike 1 | 2.2229 | 1 %: 1.3 (-0.2 / 1.3); **3 %: 0.7 (+0.5 / 0.4)**; 5 %: 2.2 (+2.1 / 0.6) |  |
| digital-call (last-step, 3 %) | heston | 3 | strike 1 | 1.0868 | 1 %: 2.1 (-1.4 / 1.6); 3 %: 1.8 (+0.0 / 1.8); **5 %: 1.4 (-0.1 / 1.4)** |  |
| digital-call (last-step, 3 %) | heston | 1 | strike 0.9 | 0.9220 | 1 %: 2.6 (+0.7 / 2.5); **3 %: 1.8 (+0.9 / 1.6)**; 5 %: 3.3 (+3.1 / 1.1) |  |
| digital-call (last-step, 3 %) | heston | 1 | strike 1.1 | 3.9949 | **1 %: 1.9 (-1.5 / 1.1)**; 3 %: 4.5 (-4.5 / 0.7); 5 %: 8.7 (-8.7 / 0.4) |  |
| digital-call (last-step, 3 %) | rough_bergomi | 1 | strike 1 | 2.0574 | 1 %: 1.9 (+0.5 / 1.9); **3 %: 1.1 (+0.3 / 1.1)**; 5 %: 1.1 (+0.9 / 0.7) |  |
| digital-call (last-step, 3 %) | rough_bergomi | 0.25 | strike 1 | 4.3048 | 1 %: 1.3 (-0.9 / 0.9); **3 %: 0.8 (+0.4 / 0.7)**; 5 %: 1.0 (+0.9 / 0.4) |  |

  - **What it says.** The fixed relative widths hold: in 32 of the 36
    configurations the product's width is within the rule's band of the
    best of three (1.5x or +2 points of delta rmse), from 3 months to 3
    years, barriers from 0.6 to 0.85 (knock-in), 1.15 to 1.5 (knock-out),
    touch levels 0.7 to 0.9, digital strikes 0.9 to 1.1, under local vol,
    Heston below Feller and rough Bergomi. The four outside it:
    - the down-and-in put at barrier 0.6 under Heston: 1 % gives 3.1 %
      against 0.3 %'s 6.5 % (noise). Under Heston the page prices it as
      parts, whose knock-out greeks take the same width;
    - the one-touch at level 0.7 under local vol: 0.3 % gives 1.1 %
      against 1 %'s 3.7 % (bias -3.1 %);
    - the digital call at strike 1.1 under Heston: 1 % gives 1.9 % against
      3 %'s 4.5 % (bias -4.5 %);
    - the up-and-out call at barrier 1.15 under Heston, whose delta is
      near zero (-0.010): relative figures say nothing; in delta units
      0.3 % is better (bias +0.001 against -0.030 at 1 %).
    The optimum moves by one grid step (0.3 % <-> 1 %) at most, and not
    in one direction a scaling would capture: the far one-touch wants a
    narrower width, the far knock-in under Heston a wider one; at 3 years
    the down-and-in put and the one-touch prefer 1 % (a sigma sqrt(T)
    trend), at 3 months the down-and-in put under Heston prefers 1 % too
    (against it). So no `|level - 1|` or `sigma sqrt(T)` rule: the widths
    stay as they are.
  - **One width to revisit.** The down-and-in put's 0.3 % was chosen for
    `joint` (the smaller width that kept its price within half an error,
    on the wrong unit). Back to `separate`, its price no longer constrains
    the width, and 1 % is the best of the three in 7 of its 11
    configurations (all of Heston and rough Bergomi, local vol at 3 years
    and at barrier 0.85), 0.3 % at the default 1-year local vol (1.7 %
    against 2.7 %) and at barrier 0.6. 1 % (its width before #324) is the
    more robust choice; it moves the displayed greeks, so it is left to
    the maintainer (#642).
  - **The 3-year up-and-out call under Heston** misses 18-21 % of its
    small delta (-0.086) at every width, so not from smoothing: on 8
    seeds at 1 %, the central difference of the QE price smoothed gives
    -0.089 (smoothing -0.003), that of the Euler run's price -0.095
    (scheme -0.007), the adjoint -0.102 +- 0.003. The Euler adjoint's
    scheme, which the diagnostics already name ("its price ..."), not the
    width.
  - **The double no-touch's width halved (#892, 2026-12-27).** The sweep
    above left it out under Heston, and the first table chose its 1 % on the
    vega, its relative delta error saying nothing where the delta is near
    zero. Counted in the error the page shows, the width moved its delta by
    more than three of them. `qm_smoothing_width_sv_bench` (CPU) measures the
    page's greeks run (Euler, the page's steps, 50,000 paths, one run's error)
    against the central difference (+- 1 % of the spot, common draws) of the
    price with no width under the same scheme, on SPY's frozen market of
    2026-12-04 (Feller 0.18). Greeks per 1 % of the spot; 16 paired seeds
    under Heston, 8 under SLV; references on 131,072 paths, 16 and 8 seeds
    (+- 0.5 % instead of +- 1 % moves the Heston delta by 0.014); each cell: bias / one run's error / rmse.

| double no-touch | reference | 0.1 % | 0.2 % | 0.3 % | **0.5 % (now)** | 1 % (before) |
|---|---|---|---|---|---|---|
| Heston, delta | -1.389 +- 0.005 | -0.03 / 0.19 / 0.19 | -0.01 / 0.15 / 0.15 | -0.07 / 0.12 / 0.13 | **-0.09 / 0.10 / 0.13** | -0.26 / 0.08 / 0.27 |
| Heston, gamma | -0.780 +- 0.012 | -0.01 / 0.13 / 0.13 | -0.00 / 0.10 / 0.10 | -0.01 / 0.09 / 0.09 | **-0.03 / 0.07 / 0.08** | -0.05 / 0.06 / 0.08 |
| SLV, delta | -1.474 +- 0.007 | +0.08 / 0.19 / 0.20 | +0.05 / 0.14 / 0.14 | +0.08 / 0.11 / 0.14 | **-0.02 / 0.10 / 0.10** | -0.18 / 0.07 / 0.20 |
| SLV, gamma | -0.899 +- 0.021 | -0.04 / 0.14 / 0.14 | -0.05 / 0.11 / 0.12 | -0.06 / 0.09 / 0.11 | **-0.06 / 0.08 / 0.09** | -0.10 / 0.06 / 0.11 |

    In the page's errors, the delta's bias goes from 3.4 to 0.9 under Heston;
    under SLV (`auto`'s model for it) from 2.5 to one the 8 seeds do not tell
    from zero (0.2 +- 0.4). The error shown grows by a third (0.076 to 0.10)
    and now covers the bias. 0.3 % ties on the delta under Heston, and loses
    under SLV and on the ranges below. Other ranges under Heston, 8 seeds,
    delta's rmse at 0.3 / 0.5 / 1 %: 90-110 % 0.16 / 0.14 / 0.30; 80-120 %
    0.084 / 0.071 / 0.081 (there 1 % has the smaller gamma rmse, 0.040
    against 0.051).
  - *Its other risks under Heston*, 1 % -> 0.5 %, bias in the page's errors
    against the preintegrated run of § #747 (typed market: spot 100, r 3.7 %,
    q 1.1 %, the same Heston fit; 8 paired seeds): rate -2.8 -> -0.9, v0
    -1.7 -> -0.7, kappa -1.7 -> -0.1, theta -2.0 -> -0.6, xi +2.4 -> +0.7,
    rho +0.4 -> +0.4.
  - *Limits.* The SLV leverage is the particle calibration (50,000), not the
    PDE production has used since #454; page and reference share it. The
    conditioned greeks (Black-Scholes, local vol) and every price are
    untouched. Not measured at 0.5 %: rough Bergomi, which takes the width
    too, and the parameter risks under SLV.
  - *The other products*, same bench and market, at their own width: bias of
    the page's greek in its displayed errors, and in brackets its z (over the
    error of the measured difference; the hard references are noisy, so a
    ratio with |z| < 3 says nothing). 8 seeds under Heston and for the two
    knock-out calls and athena under SLV (athena's first run, 4 seeds, read
    +2.6 with z 1.8: noise), 4 for the other SLV rows; the products priced
    as parts on their knock-out part.

| product | Heston delta | Heston gamma | SLV delta | SLV gamma |
|---|---|---|---|---|
| accumulator | -0.8 (-3.4) | +1.0 (1.4) | +0.4 (1.0) | -1.6 (-2.2) |
| athena-autocall | +0.4 (0.5) | -4.7 (-0.9) | +0.6 (0.9) | +0.7 (0.4) |
| barrier-reverse-convertible | +0.3 (0.6) | +0.2 (0.4) | -0.5 (-1.6) | +1.1 (0.7) |
| bonus-certificate | -0.7 (-1.4) | +0.0 (0.1) | -0.3 (-0.6) | -2.2 (-2.3) |
| corridor-variance-swap | -0.2 (-0.6) | -1.3 (-2.6) | -0.9 (-2.4) | +0.5 (0.8) |
| digital-call | -0.1 (-0.2) | -0.5 (-0.4) | -0.4 (-0.3) | -3.9 (-1.0) |
| digital-put | +0.1 (0.2) | +0.5 (0.4) | as the call | as the call |
| double-barrier-call | -1.2 (-3.8) | -0.7 (-1.8) | -1.2 (-3.0) | -0.4 (-0.9) |
| down-and-in-put | +0.6 (1.1) | +0.0 (0.1) | +0.1 (0.3) | +2.2 (2.4) |
| ladder-call | +0.1 (0.2) | -0.1 (-0.2) | +0.0 (0.0) | -0.6 (-1.1) |
| one-touch | -0.9 (-3.0) | +0.6 (0.8) | -1.1 (-0.9) | +0.5 (0.4) |
| phoenix-autocall | +0.2 (0.5) | +1.1 (1.8) | +0.5 (1.3) | -1.9 (-1.0) |
| range-accrual | +0.1 (0.2) | -0.1 (-0.2) | +0.2 (0.4) | -0.3 (-0.3) |
| reverse-convertible | -1.0 (-2.6) | +0.6 (1.2) | -0.9 (-1.3) | -1.0 (-1.3) |
| shark-fin | -0.3 (-1.2) | -0.1 (-0.2) | -0.0 (-0.1) | -0.3 (-0.3) |
| twin-win | -0.2 (-0.5) | -0.4 (-0.5) | +0.2 (0.3) | -2.8 (-2.2) |
| up-and-out-call | -1.3 (-3.6) | -0.6 (-1.5) | -1.1 (-2.5) | -0.2 (-0.6) |

    No other delta is beyond two errors with a significant z. The two
    knock-out calls are next, 1.1 to 1.4 errors, 3 to 4 % of the delta: at
    0.5 % the double barrier call's delta under Heston goes from -1.4 to -0.4
    error (rmse 0.154 -> 0.120, gamma's 0.068 -> 0.096), within the rule's
    1.5x band, so both keep 1 %. The multi-asset products are not measured.
    Outputs: `benchmarks/results/2026-12-27-892-smoothing-width-sv.txt`.
  - **Not done here:** the live site's before / after on SPY and a
    low-priced ticker for the greeks (the price side is the table above,
    on SPY). The relative width is scale-invariant (the follow-up above),
    so a low-priced ticker differs from SPY only by its surface.

**Decided and done (2026-11-11, measurements in #214).** R stays 16: at
equal total paths, R = 32 costs 1.4-2.3x in variance on smooth payoffs, and
with R = 16 the displayed error already covers the true price 92-98 % of
the time at ±1.96 (it overstates the true RMSE by 4-30 %). Points per
replicate are now the power of two nearest to paths / R on a log scale
(`sobol_points_per_replicate`, every Sobol path of the library: the generic
engine CPU and GPU, AAD CPU and GPU, the hand-written BS vanilla and Asian):
a truncated net (12 500 points at 200 000 paths) was 1.2-2.9x less
efficient per path on smooth payoffs, a barrier indifferent. The work stays
within [1/√2, √2] of the request; the diagnostics give the count. GPU
scratch per launch is capped at 1 GiB (it was 4.8 GB at once for the daily
Asian, 89 ms of a 131 ms call to allocate: compiled 134 -> 43 ms) and
`sobol_point_bits` is branchless (-2 to -5 % of the kernel). Not done, by
measurement: chunked replicates beyond 16 threads (the production container
has 2 CPUs) and Gray-code stepping on the GPU (a thread computes one point
since P1g). Left: the scratch's memory traffic, which a bridge built in time
order with O(log n) memory per path would remove.

**Speed.** Measured on 2026-11-10 (`qm_gpu_rng_bench`, V100, 2^20 points × 128 dims):
our random-access `sobol_point_bits` fills memory at 249 GB/s; the same bits
computed branchless, with a dimension's 32 directions in shared memory, at
456–500 GB/s; cuRAND's Sobol at ~820 GB/s, thanks to Gray-code stepping (one
XOR from a point to the next). cuRAND itself is not adopted (no Owen
scrambling, no inline per-path use, no CPU-only build: skill
`libraries.md`); its algorithm is.

- Branchless `sobol_point_bits` with the directions in shared memory in every
  kernel that draws Sobol points: same bits, no decision needed.
- Gray-code stepping where a thread walks consecutive points. The logical
  blocks give thread t the units t, t + 256, t + 512…: stepping needs
  consecutive units per thread, which changes the reduction order, so the CPU
  emulation changes with it (same bits CPU = GPU kept) and the prices move
  within their error. Measured in the fused kernels before deciding: the
  generator is only part of a path's cost.

### P1d — Streaming state

The script analyser already knows which samples each event reads. Where the
script allows it (no look-back to an earlier date's sample), the model hands
each event its samples as it simulates them, and the full scenario is never
stored: the daily barrier keeps `alive` and the spot, like a hand-written loop.

**Measured, not done (2026-11-11).** By the ablations of P1a, a unit's
draws and model steps cost 20.4 µs on the daily Asian against 19.5 µs for
the whole hand-written reference: storing the scenario costs at most about
5 %, and on the GPU script_path already streams (it keeps only the current
spots). Not worth reworking the models' interface for now; to revisit if a
model with heavier samples (many assets, forwards) shows otherwise.

### P1e — Every CPU thread (added after P0)

No CPU Monte-Carlo pricing uses more than one thread (§2.1). The generic
engine already reduces through logical blocks (WP 19 G4) whose partials fold
in block order: running blocks on a thread pool gives the same bits on 1 or
56 threads. First the script engine's `simulate_impl` and `price_script`
(a `threads` argument, default the available CPUs capped as the xVA does),
then nothing else: the hand-written engines are retired by P3, not threaded.
Expected gain close to the thread count on the server's 28 cores; measured,
with the bits checked on 1, 16 and 56 threads.

**Done (PR #216, 2026-11-11).** Same bits on 1, 2, 16 and 56 threads
(`tests/testSimulationThreads.cpp`, also under ASan). Through the wheel, 2 M
paths: local-vol barrier, Philox, 10.46 s on one thread, 0.89 s on 16
(×11.7), 0.54 s on 56 (×19.4); Asian under BS, Philox, 18.8 s, 1.53 s
(×12.3), 0.82 s (×22.8). Sobol caps near ×12: one task per replicate, 16
replicates. Chunking the replicates (fixed chunk size, merged in order)
lifts the cap but changes the bits once: P1c (#214). PCG32, early exercise
and AAD stay on one thread. The C++ default is no pool, so the tests run
as before; `price_script(threads=0)` uses the available CPUs, at most 16.

### P1f — Cheap gaussians on the CPU (added after P0)

A path's CPU cost is dominated by its gaussians (§2.2): Philox + Φ⁻¹ costs
more than PCG32 + Box-Muller, and Sobol needs Φ⁻¹. Measure where a path's
time goes (`perf record` on the reference and the script runs), then make
Φ⁻¹ cheap on the CPU without changing its bits: branch-light evaluation of
the same rational approximation, batched by P1a's paths so that AVX2 runs
four at once.

**Done by P1i (2026-11-11).** Φ⁻¹ is Wichura's AS 241 on the CPU as on
the GPU: no erfc, no exp, no refinement, a log and a sqrt in the tails only.
The draws of a daily Asian unit then cost 7.1 µs (28 ns a gaussian, Philox
included), less than a quarter of the unit: not the bottleneck any more.
Batching Φ⁻¹ over P1a's lanes (AVX2) is left: the wheel is built without
-march=native, and the draws are no longer where the time goes.

### Decision point

**Settled (2026-11-11): P1a meets the target, no runtime C++ compilation.**

If P1a misses the 1.5× target on the CPU, the next step is compiling scripts
to C++ at run time (as P1b does for CUDA), approved in principle. It needs a
C++ compiler in the production image, which today has none
(`web/Dockerfile.prod`): how to ship it (full toolchain, or a JIT library
such as LLVM ORC) is decided with the measurement in hand.

**WP 19 §9.1 measured again (2026-11-11, `ncu`, one V100, P1a's tree):**

| Kernel | Registers | Occupancy, theoretical / achieved | `no_instruction` stall (cycles per issued instruction) |
|---|---|---|---|
| Interpreter, up-and-out BS | 126 | 25 % / 24 % | 2.6 |
| Compiled, up-and-out BS | 64 | 50 % / 49 % | 0.4 |
| Interpreter, Asian local vol | 126 | 25 % / 25 % | 0.6 |
| Compiled, Asian local vol | 62 | 50 % / 48 % | 0.9 |

WP 19 §9.1 had 128 registers, 25 % occupancy and 12–15 cycles of
`no_instruction` per issued instruction; P1b's first compiled kernel still
had 9. Compilation with specialisation halved the registers, and Φ⁻¹ called
rather than inlined (P1h) then AS 241 (P1i) emptied the instruction-cache
stalls.

Acceptance: §11's P1 column; every script of the library prices to the same
bits through the batched interpreter and the compiled GPU kernel as through
today's interpreter; the WP 19 §9.1 table measured again (occupancy,
`no_instruction`).

## 6. P2 — Model-aware primitives in the language

What hand-written engines know about their product, made available to every
script:

- **Continuous barrier monitoring with the bridge correction**: a primitive
  that returns the probability of not crossing a level between two
  consecutive simulation dates, given the model's volatility on that step
  (exact for BS, local-vol approximation at the step's start). With it, the
  survival indicator becomes a product of probabilities: the conditional MC
  of `barrier.cpp`, for any script.
- **Smoothed indicators**: the fuzzy evaluator (WP 16c) already exists on the
  tree; carry it into the bytecode and the compiled kernels.
- **Analytic controls**: a script declares a control payoff (another script)
  whose expectation a closed-form pricer of the registry knows under the
  model (the geometric Asian under BS, the vanilla for a barrier). The engine
  regresses it out like the generic controls of WP 19 §2.5.

Every language change updates `api/app/assistant/prompt.py`, whose examples
`pytest` checks against the parser (CLAUDE.md).

Acceptance: the barrier with the primitive matches the hand-written engine's
continuous-monitoring price (bridge on) within error; the arithmetic Asian
with its declared control reaches the hand-written engine's variance.

**Follow-up done (2026-11-16): the bridge survivals on the GPU.** P2's
survivals ran on the CPU only, waiting for WP 27's IR. They are now in its
paths and in the compiled kernels, prices and risks, under Black-Scholes and
local vol (WP 27 §14.12): a local-vol knock-out call at 200 000 points, 3.6 s
on two CPU threads → 0.016 s on one V100, with AAD risks 14.3 s → 0.05 s.
Barrier monitoring under Heston, SLV and several assets stays refused, by the
CPU models as by the IR.

## 7. P3 — Catalogue products as scripts

Each Monte-Carlo route of the registry gets a **C++ script builder**: the
instrument's terms written as a script, priced by the generic engine. The
builder lives in the C++ pricers (not in Python), so that the wheel, the API
and the CLI use it. `api/app/scripted_payoffs.py` already does it in Python
for the dated Asian, lookback and barrier: it is the precedent, and moves to
C++.

Order, by value and by what the language already supports:

1. barrier and lookback (BS, local vol), Asian (BS, local vol);
2. worst-of and best-of, basket, mountain, autocall (BS);
3. variance and volatility swaps, dispersion;
4. quanto vanilla; caplet, cap/floor and bond option under the short-rate
   script models.

For each: cross-engine test (§1), §11 row filled, old engine deleted. Greeks
change method (bump with common numbers → AAD): the numbers shown on the site
move within their error; the pull request says so.

Acceptance: `src/engines/mc/` keeps only the generic engine, the model
kernels and what the GPU needs; every catalogue Monte-Carlo price comes from a
script.

**The local-vol endpoint's vanilla (follow-up, 2026-11-12).**
`price_local_vol_mc`, the Monte Carlo of the API's `/local-vol/price`, was a
hand-written log-Euler loop outside the registry (`engines/mc/local_vol.cpp`,
PCG32 + Box-Muller, antithetic, five bumped re-simulations for the greeks).
It is now a script route (`pricers/adapters/equity_vanilla_lv.cpp`, builder
`script_builders::european`): the same scheme and steps (local vol read at
each step's start), Sobol, the GPU when present. The retired loop stays in
`tests/testLocalVol.cpp` as the oracle on a skewed surface; parity and the
grid's parallel-shift vega are checked there too. Same inputs as the API's
defaults (50 000 paths, 252 steps a year, one year, K = 95, skewed surface),
one V100:

| | Price | Std error | Time with greeks | Price only |
|---|---|---|---|---|
| Retired loop (CPU, one thread) | 12.403 | 0.063 | 3.3 s | 0.56 s |
| Script route (GPU, Sobol) | 12.468 | 0.0017 | 0.07 s (0.62 s cold) | 0.006 s (0.54 s cold) |

The cold times are the kernel's compilation (NVRTC), paid once per shape and
process; WP 27's lot L1b removes it. Left in `src/engines/mc/` outside the
generic engine: the plain vanilla's `BSEuroVanillaMCEngine`, the GPU's
reference kernel.

**The American option by Longstaff-Schwartz (follow-up, 2026-11-18, #313).**
The maintainer's decision: the site offers Analytic and Monte-Carlo only, so
the American, priced by the binomial and trinomial trees until then, becomes
a script route (`pricers/adapters/equity_vanilla_american.cpp`, builder
`script_builders::american`, `EngineKind::MonteCarlo`). The trees stay in the
registry, for the portfolio's daily marks and as the oracle
(`tests/testAmericanLsm.cpp`).

- A Bermudan on `exercise_per_year` dates a year (50 by default) stands for
  continuous exercise; the rule is Longstaff & Schwartz's
  (`engines/mc/lsm.hpp`), fitted once at the route's model and held fixed in
  every run, the bumped ones and the adjoint included (`price_by_script`,
  which had no early exercise before).
- The script gates `exercise()` with a condition every optimal exercise
  meets: the payoff in the money and above the forward held to the expiry,
  S e^(-q tau) - K df(T) for a call. The generic rule otherwise fits every
  path whose value exercising would change -- an out-of-the-money put that
  ends in the money among them -- and was 0.7 % low on an at-the-money put;
  on a call with r = 5 %, q = 4 %, whose premium is 0.015, it exercised below
  rK/q and priced under the European (8.081 against 8.103).
- A call with no dividend and r >= 0 is the European, priced as such
  (Merton 1973): exact, where any estimated rule loses value.
- The pilot is quadratic in the number of dates (each path re-run on every
  date it reaches): 2.4 s on one thread at 50 dates, 0.4 s on the API's
  threads (`PricingSettings::mc_threads`, 0 = the available CPUs, at most 16;
  the C++ default stays 1), the same bits.

S = K = 100, T = 1, r = 5 %, sigma = 20 %, 100,000 Sobol paths, against a
4,000-step binomial tree:

| | European | Tree | LSM | Gap |
|---|---|---|---|---|
| Put, q = 0 | 5.5735 | 6.0902 | 6.0763 ± 0.0053 | -0.23 % |
| Put, q = 4 % | 7.1466 | 7.3055 | 7.2946 ± 0.0054 | -0.15 % |
| Call, q = 4 % | 8.1026 | 8.1178 | 8.1009 ± 0.0058 | -0.21 % |
| Call, q = 8 % | 6.1430 | 6.5419 | 6.5157 ± 0.0061 | -0.40 % |
| Call, q = 0 | 10.4506 | 10.4501 | 10.4506 (European) | 0 |

The gap is the Bermudan's and the estimated rule's, both lower bounds for the
holder. The tree's gamma is no oracle: on the European call it gives 0.0206
where the closed form gives 0.01876 (the script route: 0.0188).

**One catalog of scripts, Analytic and Monte-Carlo only (follow-up, 2026-11-18, #313).**
P3 moved every Monte-Carlo route onto scripts but left the site's catalog in
two halves: the twelve hand-written pricers next to the 46 scripts of the
library, nothing deduplicating them, so the Price page listed the same
product twice (European option and European call, Barrier option and
Up-and-out call, ...). The maintainer's decision: the scripts are the
catalog; the hand-written pricers leave the site and stay in the library,
the API and the tests as oracles. Three lots:

- **b1 (this pull request).** The Price page lists the library's scripts
  (`web/src/shared/products/catalog.ts`: the hand-written equity entries are
  `PORTFOLIO_ONLY`, an old link to one opens the script that replaced it).
  The library gains an **American put** (`american-put.qms`: weekly
  `exercise()`, Longstaff & Schwartz on the moneyness spot / s0, considered
  only in the money; 0.38 % under a 4,000-step tree under Black-Scholes --
  on the spot alone, which ignores that the strike moves with s0, it was
  1.5 % under) and a **quanto call** (`quanto-call.qms`, header `# quanto:
  USD`: one underlying in its listing currency on `underlyings`, paid in
  dollars; greyed out on the page until data-ingest stores the dividend
  yields of non-US listings, which only ten US tickers have today). No
  American call: on a dividend payer the bound that keeps the estimated rule
  above the European needs the dividend, which a script does not see; on a
  non-payer it is the European call. **Analytic** is offered where a closed
  form exists (`engine: "analytic"` on `/price/scripted-product`,
  `ANALYTIC_SCRIPTED`): the European and the digital call, whose strike the
  library fixes on the start date t1, so forward starts --
  S0 e^(-q t1) C(1, k, T - t1) and P e^(-rT) N(d2) -- at the at-the-money
  implied vol of the ticker's smile, equal to the script's Monte-Carlo under
  that flat vol within its error (`api/tests/test_scripted_analytic.py`).
  The site's engines are Analytic and Monte-Carlo only.
- **b2a.** The bonds and the future as scripts. A library header
  `# market: rates` marks a product with no stock: it is priced by Hull-White
  fitted to the chosen currency's government curve (USD, EUR or JPY, those the
  database derives), the hybrid model's stock unread -- the request asks for
  no ticker and refuses one. The zero-coupon and the semiannual fixed-rate
  bond: Analytic is the script valued with no short-rate volatility (its
  flows deterministic, each discounted by the curve -- the curve's PV exactly,
  for any payoff linear in it), Monte-Carlo agrees within its error (USD
  2026-11-16: 95.7196 against 95.7201 ± 0.0004 for the 4 % five-year bond).
  The future becomes the library's equity forward, with a forward-start
  closed form (AAPL: 12.7414 against Monte-Carlo 12.7408 ± 0.0042). Their
  hand-written entries leave the catalog (the future stays a portfolio form),
  old links open the scripts.
- **b2b.** The swap and the swaptions as scripts on the market the rates
  workbench already priced on: a header `# curve: sofr` puts a rates product
  on the USD SOFR curve bootstrapped from the swaps DTCC published (one
  curve: SOFR discounts and projects), with Hull-White `(a, sigma)`
  calibrated to the ATM normal vols implied from the swaptions traded over
  the last ten days (`rates_derivatives.sofr_hull_white`, the same quotes and
  the same calibration as the `usd-sofr` set; 2026-11-17: a = 0.048,
  sigma = 120bp, 5bp RMSE on 20 points). `hull_white.curve = "sofr"` on the
  request; mean reversion and sigma are the calibrated ones unless given.
  Three scripts: a five-year payer swap (annual `fwdRate()` against the
  fixed rate), a one-year-into-five European swaption (the swap's value at
  expiry from `df()`, which reads the simulated bond prices) and the
  co-terminal Bermudan (yearly `exercise()`, Longstaff-Schwartz on the
  swap's value, in the money only). Their oracles price the same model on
  the script's own dates (`qm.hull_white_swap_on_dates`): Analytic for the
  swap is the curve's value of its legs; for the European it is the
  Hull-White closed form (191,794.5 against Monte-Carlo 191,815.6 ± 33.1 on
  2026-11-17); the Bermudan's lattice is a test oracle, Longstaff-Schwartz
  within 1.5 % under it. Analytic gives DV01 (every SOFR par quote +1bp, the
  curve rebuilt, `(a, sigma)` held), its gamma and the vega to sigma. The
  hand-written swap and swaption entries leave the catalog (old links open
  the scripts), along with their quote editor and the illustrative EUR
  two-curve set. Their results become the Diagnostics of the scripts: the
  same trade on the rates engines on a regular grid, with the curve, the
  calibration point by point, the cash flows, the swaption under Bachelier,
  Black and SABR, and the Bermudan on the lattice. 
- **b2c. Curve adjoints.** The Hull-White hybrid
  (`models/hybrid/hull_white_equity_sim_model.hpp`) differentiates the short
  rate's sigma (`rate_vol`, a held) and its curve on the tape. With a fixed,
  the step's moments scale exactly: the drifts and y(t) as sigma², the rates
  rows of the Cholesky factor as sigma. So they are computed once at
  sigma = 1 and scaled on the path, and the simulation stays exact. The
  curve enters only through log P(0, ·) at known dates, which is linear in
  the pillars' log discount factors (`DiscountCurve::log_discount_weights`).
  The model takes `CurveFactors`, a basis of zero-rate moves, one parameter
  per column. The API passes the bootstrap's Jacobian dz/dq for the SOFR
  curve, so each risk is to a par swap rate (a bucketed DV01). For a
  government curve it passes the identity, so each risk is to a pillar's
  zero rate. Both get a parallel column, and every risk comes with its own
  Monte-Carlo error. That is why the map is built into the model, unlike
  xVA lot X8, which applies its Jacobians batch by batch: the script engine
  reports no per-batch risks. 2026-11-17, 100,000 paths, against the closed
  form's bumps: swap DV01 4,369.42 ± 0.02 vs 4,369.43; European swaption
  DV01 2,075.07 ± 0.44 vs 2,074.96, vega 1,542.76 ± 0.12 vs 1,542.75 per bp
  of sigma. The Bermudan gets them too, by Longstaff-Schwartz. Rates scripts
  request `greeks_method = "aad"`. The response drops the hybrid's unread
  stock; rho and vega are the parallel and sigma risks, (a, sigma) held, as
  the closed form's bump does.
  **Done (issue #320): the risks with the calibration followed.** The model
  also differentiates the mean reversion: a enters the step's moments non-
  linearly, so init tabulates each moment's derivative in a (forward-mode
  duals through the same Gauss-Legendre quadrature and Cholesky factor) and
  the path reads m + da m', da a parameter at 0. A curve factor may move a
  and sigma too (`CurveFactors::mean_reversion`, `sigma`), their moves
  recorded in init, before the paths. Price and the held risks keep their
  bits (tests compare them with `==`). On the SOFR curve with (a, sigma)
  calibrated, the API adds, after the held risks: `swap_rate_recal[t]` and
  `curve_parallel_recal` (dz/dq plus the calibration's d(a, sigma)/dz dz/dq),
  `swaption_vol[xXt]` (d(a, sigma)/dvol, no curve column) and
  `mean_reversion`. The map is xVA's (lot X8), moved to
  `hull_white_calibration_sensitivity` and bound for Python, with the
  gradient's Hessian step at 1x the Jacobian's (xVA keeps 10x, which biases
  it by ~1e-3: #637). Each is a direction of the tape with its own error.
  2026-12-15, 100,000 paths, European 1Yx5Y payer at 4.6 % on the test
  market, against rebuild-recalibrate-reprice of the closed form: vega
  1Yx5Y 753.30 ± 0.05 vs 753.32 per bp of normal vol, 10Yx10Y -318.68 ±
  0.02 vs -318.66; DV01 5Y quote 1,019.74 ± 0.19 vs 1,019.67 (held:
  1,034.60), parallel 2,078.93 ± 0.39 vs 2,078.79 (held 2,096.82). Cost:
  the adjoint run takes ~1.5-1.7x the held-only one (European 0.10 s vs
  0.07 s, Bermudan 0.28 s vs 0.17 s). Not done: a fixed or at a bound is
  frozen (its moves are 0), as in xVA.
- **b3. The portfolio books scripts** (decided by the maintainer on
  2026-11-18: positions converted, closed form where there is one, rates
  scripts included).
  - **Booking.** A position (`ScriptSpec`) holds the product's script,
    rendered with its terms on the trade date (`lead_days = 0`: the first
    date falls in the week of the trade), so its dates are the contract's
    from then on. `POST /api/portfolio-valuation/script/quote` books it and
    values it that day, which is the default price. "Add to portfolio" is
    offered from every single-underlying script and every rates script.
    Products on several underlyings and quantos are refused, because no
    correlated history is stored for them.
  - **Marks** (`portfolio_scripts.py`, one per day, stored once).
    - Past fixings are replayed on the stored closes.
    - A past exercise date is a right not used, a new engine setting
      `ScriptSettings::past_rights_unexercised`: the event is skipped, where
      it used to be refused.
    - The flows already paid stay in the mark, not compounded. The engine
      now reports them (`ScriptedProduct::historical_payments`), because
      the ledger has no cash account; this is the convention of the rate
      trades.
    - A rates script's past events that read the curve are taken out (its
      terms kept), and what they paid is valued on the curve of their own
      date (`season`).
    - Closed form where there is one. Converted positions use their
      hand-written pricer (`closed_form`). The European, the digital and the
      forward use the vanilla on the smile, the digital and cost of carry
      once their strike is fixed. Bonds and the swap use the day's curve.
      The European swaption uses Hull-White's closed form on the day's SOFR
      curve and calibration.
    - Monte-Carlo otherwise, on the desk policy's model (stochastic-local
      vol, local vol, Black-Scholes at the realised-vol proxy; Hull-White
      calibrated to the day's swaptions), with the same draws every day.
  - **Conversion.** Portfolio version 3: on read (`migrate`), each
    hand-written derivative becomes the script of its payoff, its terms kept
    as its closed form, so it marks as before. In production that is 3
    European vanillas, plus the demo portfolios.
  - **xVA.** A converted European stays the netting set's equity option. A
    SOFR script is a scripted trade of the exposure engine, seen from the
    day: its past events taken out, their terms carried (`for_exposure`).
    The rest is left out, and the response says so.
  - **Front end.** The hand-written equity and bond descriptors are deleted
    (`catalog.ts`, `portfolioProducts.ts`, `DerivativeFields`), and so is
    the payoff profile that served them. The trade form books library
    products (`ScriptFields`), and a position links back to its product on
    the Price page.
  - Tests: `tests/testScriptSeasoned.cpp`, `api/tests/test_portfolio_scripts.py`,
    `script-booking.integration.test.tsx`.

**Follow-up (2026-11-18, the Price page's products).** Decided by the
maintainer:
- **Products start today.** A library product on a stock now starts on
  the valuation date, its first fixing today's spot
  (`product_templates.start_on`, the `historical_fixings` of
  `price_script`). Its levels in % of the initial level are therefore % of
  today's spot: a true European, not a forward start a week ahead. Its
  delta is the one a desk quotes (the European call's moved from 0.08 to
  about 0.55).
  - The closed forms are plain Black-Scholes at a fixed strike: European
    and digital calls and puts, and the forward.
  - The library gains the European put and the digital put.
  - A rates product keeps its start a few days ahead, because its first
    coupon reads the curve, which a past date cannot.
- **A maturity on every product.** Equity scripts get one `maturity`
  field: their dates stretch from the start (`product_templates.stretch`),
  and a schedule keeps its frequency. A swap or a swaption is written for
  the asked length in whole years, with an `expiry` for the swaptions
  (`RATES_GENERATED`).
- **Page.** Payer or receiver is a menu (param unit `side`). Tickers come
  from a menu of the database's markets (`shared/market/TickerSelect`).
  The device is Auto by default. Multi-asset products default to 20,000
  paths: their local-vol adjoint runs on the CPU.
- **Typed inputs** (2026-11-19). Every product can be priced on inputs
  typed by hand, with nothing read from the database: a fictitious
  underlying or market. The Price page's "Market inputs" switch offers it.
  - One underlying: spot, vol, dividend and rate under flat Black-Scholes,
    the closed forms included.
  - Several underlyings: per-underlying spot, vol and dividend, plus one
    correlation for every pair.
  - Rates: a flat curve at `rate`, with Hull-White's a and sigma
    (`hull_white.curve = "flat"`), the closed forms included.
  - In typed mode the page hides the model comparison, the market vega and
    "Add to portfolio", and labels the result's provenance "manual".

## 8. P4 — Multilevel Monte-Carlo

### 8.1 The method

With P_l the payoff computed on a time grid of step h_l = h_0 / M^l (M = 2),
the telescoping sum

```latex
\mathbb{E}[P_L] = \mathbb{E}[P_0] + \sum_{l=1}^{L} \mathbb{E}[P_l - P_{l-1}]
```

is estimated level by level, each with its own number of paths N_l, the fine
and coarse payoffs of a level computed **on the same Brownian path** so that
their difference has a small variance V_l. For a target root-mean-square
error ε, the optimal numbers of paths are (Giles 2008; Giles & Szpruch 2012
§2.6)

```latex
N_l = \left\lceil 2\varepsilon^{-2} \sqrt{V_l / C_l} \sum_{k=0}^{L} \sqrt{V_k C_k} \right\rceil
```

with C_l the cost of one sample of level l. If the bias decays as h^α, the
level variance as h^β and the cost grows as h^-γ, the complexity is ε^-2 when
β > γ, ε^-2 (log ε)^2 when β = γ, and ε^-2-(γ-β)/α when β < γ (Giles 2008,
Theorem 3.1). Plain Monte-Carlo with a biased scheme costs ε^-3 for α = 1.

### 8.2 Where it helps, and where it does not

MLMC removes the cost of a **discretisation bias**. It brings nothing where
the simulation is exact between the product's dates.

| Case | Bias to remove | MLMC |
|---|---|---|
| BS, any product on its event dates | none (exact log-normal steps) | no gain: not measured as one |
| Local vol, Heston, SLV, rough Bergomi | time step of the scheme | **yes**: the main target |
| Continuously monitored barrier, lookback | monitoring between dates | yes, with the P2 bridge primitive for the variance decay |
| Daily-monitored barrier under BS | none | no gain |

### 8.3 Coupling in the timeline architecture

- Level l's simulation grid is the product timeline merged with a uniform grid
  of step h_l; the coarse grid of level l is level l−1's, so every coarse date
  is a fine date.
- The engine draws the fine Brownian increments; the coarse increments are
  sums of fine ones over each coarse step. `BrownianLayout` already describes
  which draws are Brownian increments and on which times; it is what lets the
  engine build the coarse draws for any model without knowing it.
- `ISimulationModel` gains a level-aware `init` and a coupled
  `generate_path(fine_gaussians, fine_path, coarse_path)`; models with
  non-Brownian draws (jumps) stay out of MLMC at first.
- The product is evaluated twice per sample (fine and coarse scenario); the
  level's sample is the difference.
- Draws are keyed by (seed, level, path): reproducible, and independent
  between levels, as the estimator requires.

### 8.4 Algorithm

Giles's adaptive algorithm (Giles 2015 §3; Giles & Szpruch 2012 §2.6):
start with L = 2, estimate V_l and C_l on a pilot of N = 10^3 to 10^4 paths a
level, set N_l by §8.1, add paths, test the bias on the last two levels
(max(|Ŷ_{L−1}| / M^α, |Ŷ_L|) < (M^α − 1) ε / √2), add a level if it fails.
α and β are estimated by regression on the levels, not assumed.

### 8.5 Scheme

Euler on the log-spot gives β = 1 for local vol: β = γ, complexity
ε^-2 (log ε)^2. **Milstein** gives β = 2 for a scalar diffusion (Giles &
Szpruch 2012), complexity ε^-2, and is what makes P5 worthwhile (§9). For
local vol the Milstein term needs ∂σ_loc/∂S, read from the Dupire grid's
interpolation. Heston and SLV start with the existing full-truncation Euler;
Milstein for them is a later decision.

### 8.6 Tests

- **Euler-GBM test bed**: GBM stepped by Euler on S (not log S), whose bias is
  O(h) against a known exact price; measure α ≈ 1, β ≈ 1 (Euler) and β ≈ 2
  (Milstein) in log-log.
- **Complexity**: cost against ε in log-log, slope ≈ −2 (Milstein) against
  ≈ −3 for plain MC at the same bias.
- **Local vol**: MLMC reprices the vanillas the Dupire grid was built from,
  within ε.
- MLMC = plain MC on the finest grid, within error.

### 8.6a P4a: time-step MLMC in the generic engine (done, 2026-11-12)

Sub-lots of P4: **P4a** the engine (this section); **P4b** Milstein for local
vol and the complexity slope; **P4c** scripts and registry routes through
MLMC when the product suits it, announced in the diagnostics; **P4d** the
approximate-Φ⁻¹ axis (§8.7).

`engines/mc/mlmc.hpp`: `simulate_mlmc` (Giles's adaptive algorithm, §8.4,
M = 2) and `simulate_mlmc_fixed` (given paths per level, for tests and
measurements), CPU, one thread, PCG32 + Box-Muller, the payoff of the
product's first label.

**Departure from §8.3.** The model does not generate the coupled fine and
coarse paths. It only accepts a refinement (`ISimulationModel::
set_refinement(r)`: every step of its own grid split into r equal steps,
`refine_steps` in `core/timegrid`), and the engine holds two clones, at 2^l
and 2^(l-1), and sums the fine Brownian increments over each coarse step,
through `brownian_layout()`. Why: the model stays unaware of MLMC, any model
that describes its increments couples without a line of its own, and r = 1
leaves every existing bit as it was. The grids nest exactly (a step divided
by a power of two), so the coupling matches dates with a 1e-12 tolerance,
not `TIMELINE_EPS` (an hour, longer than a fine level's step);
`event_indices` now takes the closest step to an event for the same reason
(no change on grids whose steps are a day or more). Models that accept a
refinement: local vol (log-Euler). Black-Scholes refuses (no time-step
bias); Heston, SLV and the multi-asset models come with P4b/P4c.

Tests (`tests/testMlmc.cpp`): nested grids; a flat surface's correction
levels are zero to rounding (the coupling's sharpest check); the telescoping
sum equals plain Monte Carlo on the finest grid within error; the §8.6
Euler-GBM test bed (Euler on S, E[S_T] = S0 (1 + r h)^n known): alpha
= 1 ± 0.15, beta = 1 ± 0.25, each level's mean the analytic difference of
biases, the adaptive run reprices the forward within 3 eps; local vol:
beta ~ 1, gamma = 1. The weak error of log-Euler under the test's skewed
surface is too small (~0.009 on level 1) to measure alpha without ~1e8
paths: the test bed measures it.

Measured (one thread, skewed local vol, one-year call K = 95, monthly level
0; cost in model steps; plain = 2 V_0 / eps^2 paths on the finest grid
MLMC chose):

| eps | Finest level | MLMC cost | Plain cost | Gain | Time |
|---|---|---|---|---|---|
| 0.04 | 2 | 5.9e6 | 1.3e7 | 2.2× | 0.38 s |
| 0.02 | 4 | 3.6e7 | 2.1e8 | 5.8× | 2.2 s |
| 0.01 | 4 | 1.4e8 | 8.3e8 | 5.8× | 9.0 s |
| 0.005 | 7 | 9.5e8 | 2.7e10 | 28× | 58 s |

Open for P4b (done, §8.6b): alpha estimated by regression over noisy level means swings
(0.66 to 2.2 in the runs above), and the bias test divides by 2^alpha - 1; a
large estimate stops adding levels early (eps = 0.01 stopped at level 4 with
alpha 2.2). Giles's code has the same estimator; Milstein (beta = 2) and a
floor or prior on alpha are the candidates, decided on measurements.

### 8.6b P4b: Milstein for local vol, a robust alpha (done, 2026-11-12)

**Milstein.** `mc::local_vol_milstein_step` (`models/equity/path_steps.hpp`)
steps the log-spot X = ln S with the Milstein term of its diffusion
b(X) = σ(e^X, t), b' = S ∂σ/∂S:
X += (r − q − σ²/2) dt + σ √dt z + ½ σ (S ∂σ/∂S) dt (z² − 1). The slope comes
from the Dupire grid's bilinear lookup (`mc::local_vol_with_slope`: the
strike interpolation's slope blended in time, 0 outside the strike grid and
where the floor binds). Opt-in (`LocalVolSimModel::set_milstein`,
`ScriptModelSpec::milstein`): log-Euler stays the default, no bit moves. CPU
only (the device steps log-Euler; `describe_device` refuses), and the
deflated spot is no longer an exact martingale on the grid
(`deflated_spot_mean` refuses, so the generic spot controls stay off).

**alpha.** The regression now uses only the levels whose sample mean is
resolved (|mean| > 2 standard errors), 1 (the weak order of Euler and
Milstein) when fewer than two are. P4a's swings (0.66 to 2.2) came from
regressing on means lost in their noise.

Measured (`tests/testMlmc.cpp`):

- smooth surface (σ linear in S, no grid node on the paths' range):
  beta = 2.00 with Milstein, 1.02 with log-Euler;
- Milstein-GBM test bed: MLMC cost against eps in log-log, slope −2.01
  (Giles 2008, Theorem 3.1: O(eps^-2) when beta > gamma);
- the toy skewed grid of §8.6a (5 strike nodes, 80 % to 10 % vol), whose
  bilinear interpolation has large kinks at the strike nodes (∂σ/∂S jumps):
  beta = 1.66 with Milstein. The production grid (100 x 50, from SVI) is not
  measured yet (§9.1). Gains over plain
  Monte Carlo at equal error, one thread:

| eps | log-Euler MLMC | Milstein MLMC |
|---|---|---|
| 0.02 | 2.2× (1.6 s) | 10.5× (1.2 s) |
| 0.01 | 28× (14.8 s) | 20× (5.1 s) |
| 0.005 | 28× (59 s) | 38× (22 s) |

With the robust alpha, log-Euler goes to level 7 at eps = 0.01 instead of
stopping at 4 on a noisy estimate: dearer, but its bias is controlled.
Milstein's level-0 bias is larger (0.078 against ~0.002 for log-Euler on
level 1) and resolved, which is what makes its alpha stable (0.94–1.17).

Left: Milstein for Heston and SLV (the doc's later decision, §8.5); beta on
the production Dupire grid, to measure before any change to how σ_loc is
read (§9.1).

### 8.6c P4c: MLMC opt-in through the script engine (done, 2026-11-12)

The maintainer chose opt-in (2026-11-12): the CPU pseudo-random MLMC is
slower than the default Sobol/GPU route until P5/P6, so no default route
moves; what it brings today is a controlled discretisation bias.

- `PricingSettings::mc_mlmc_eps` (0: off), read by `simulate_script`. The
  engine checks that the script suits it -- no early exercise, one payoff
  label, a model that refines its grid -- and otherwise runs the usual route,
  adding "(no multilevel Monte Carlo: <why>)" to the diagnostics. The
  diagnostics of an MLMC run give the levels, paths per level, alpha, beta,
  gamma, the target and the estimated remaining bias.
- Bindings: `price_script(..., mlmc_eps=0.0, milstein=False)`; under AAD
  greeks the plain engine runs, and says so.
- API: `ScriptRequest.mlmc_eps` and `ScriptRequest.milstein` (price only;
  `n_paths`, `sampler` and `device` are then ignored). The front end does not
  expose them yet.
- Registry routes (`price_by_script`) are unchanged: their greeks need the
  adjoint and the common-number differences, which MLMC does not give yet.

Left in P4: the Dupire vanillas repriced within eps on a calibrated surface
(acceptance of §8.6), Heston/SLV refinement, greeks per level, P4d (§8.7).

### 8.7 A second axis: approximate random variables (nested MLMC)

Added 2026-11-11, after P1h. The levels above differ by their time step. They
can also differ by **how the gaussians are made**: Φ⁻¹ exact on the fine
level, a cheap approximation on the coarse one, both applied to **the same
uniform** (Sheridan-Methven & Giles, *Approximating inverse cumulative
distribution functions to produce approximate random variables*, ACM TOMS
49(3), 2023, arXiv:2012.09715; analysis in Giles & Sheridan-Methven,
*Analysis of nested multilevel Monte Carlo using approximate Normal random
variables*, arXiv:2102.08164). The telescoping sum

```latex
\mathbb{E}[P^{\text{exact}}] = \mathbb{E}[P^{\text{approx}}]
  + \mathbb{E}[P^{\text{exact}} - P^{\text{approx}}]
```

is unbiased; the correction's variance is small because both payoffs share
their uniforms, so few paths pay for it. Their approximations are far coarser
than ours (piecewise constant or piecewise linear Φ⁻¹) and they report 5–7×
with Euler-Maruyama. The same telescoping idea with reduced *arithmetic*
precision corrected by a double-precision level: Brugger, de Schryver, Wehn,
Omland, Hefter, Ritter et al., *Mixed precision multilevel Monte Carlo on
hybrid computing systems*, IEEE CIFEr 2014; Omland et al. in *FPGA Based
Accelerators for Financial Applications* (Springer, 2015); Haas & Giles,
*A nested MLMC framework for efficient simulations on FPGAs*,
arXiv:2502.07123 (2025).

What it changes in §8.2: this axis does not need a discretisation bias, so it
applies **where time-step MLMC brings nothing** -- Black-Scholes products on
their dates, daily-monitored barriers. With a time-stepped model the two axes
combine (nested MLMC).

| Case | Time-step MLMC (§8.2) | Approximate Φ⁻¹ (this section) |
|---|---|---|
| BS, any product on its event dates | no gain | **candidate** |
| Local vol, Heston, SLV, rough Bergomi | yes | yes, nested with the time step |
| Discontinuous payoffs (digitals, barriers, autocalls) | variance decays more slowly | same: paths near the threshold flip between the two Φ⁻¹, smaller gain (the case the analysis paper treats) |
| Early exercise (LSM) | known in the literature, much harder | same; no bytecode for `exercise()` yet anyway |
| Jumps | out of P4's first cut | out |
| AAD greeks | per level | Φ⁻¹ acts on the uniforms, not the parameters: no obstacle in principle, to check |

The script analyser already knows a product's dates, discontinuities and
exercise: the engine should choose for itself whether a product goes through
MLMC (either axis) and say so in the diagnostics, as it announces its model
choice; the products it does not suit stay on plain Monte-Carlo.

Experiment for P4 (issue #210): approximate Φ⁻¹ plus its correction level,
measured on a BS vanilla (where time-step MLMC gains nothing) and on a BS
digital (the hard case), against plain Monte-Carlo at equal RMS error; the
estimator must equal plain Monte-Carlo within error, and the correction
level's variance decay must be measured, not assumed.

**Measured first (P4d, 2026-11-12): not worth doing on our paths.** The gain
is bounded by Φ⁻¹'s share of a path. CPU, one thread, on the most favourable
case, a Black-Scholes vanilla (one draw per path, an exact step):

| | ns |
|---|---|
| Φ⁻¹, AS 241 (since P1i) | 12.5 per draw |
| Φ⁻¹, piecewise-linear table, 1024 cells (the papers' kind of approximation) | 6.9 per draw |
| One path through the generic engine, Sobol | 92 |

A free Φ⁻¹ would save 13.5 % of the path, the table 6 %, before paying the
correction level. The papers' 5–7× came from an Euler step whose inverse CDF
dominated the cost; AS 241 (P1i) removed that on the CPU, and on the GPU the
Halley step it replaced was the 37 % of the P1i ablations.

**The full experiment, run anyway at the maintainer's request (2026-11-12).**
`engines/mc/approx_inverse_cdf.hpp`: `PiecewiseLinearInverseCdf` (equal cells
of p in [1/2, 1), mirrored; the last cell calls the exact Φ⁻¹, so the
approximation stays bounded) and `simulate_approx_inverse_cdf` (the
approximate level, the correction on the same uniforms, and plain exact
paths, each timed). Gain = plain cost over two-level cost at equal RMS
error with the optimal split, costs in wall time per sample (one thread,
Black-Scholes, PCG32 uniforms):

| Product | 256 cells | 1024 cells | 4096 cells | Correction variance, 256 → 4096 |
|---|---|---|---|---|
| Vanilla call | 1.15× | 1.17× | 1.12× | 4.2e-4 → 2.8e-5 (price variance 217) |
| Digital (the "hard" case) | 1.17× | 1.24× | 1.19× | 0: no path flipped in 1e6 |
| Arithmetic Asian, 52 weekly dates | 1.06× | 1.08× | 1.09× | 6.7e-5 → 3.0e-6 (price variance 65) |

The two-level estimator equals plain Monte Carlo within error (tested). The
digital is not hard here: the table's error near the threshold is ~1e-7, so
paths do not flip; the correction is free, and the gain still stops at the
13.5 % bound. Tests (`tests/testMlmc.cpp`): the table's accuracy and exact
tail, the estimator unbiased, the correction's variance falling with the
cells; no timing assertion (#223 is a flaky one).

Conclusion: **8–24 %, not 5–7×**. Not wired into any route. To revisit only
where draws dominate a path again (reduced precision on the GPU, many
factors).

## 9. P5 — Multilevel quasi-Monte Carlo

Each level's paths are Sobol points (Brownian bridge on the level's fine grid,
the coarse increments aggregated from the fine ones), randomised by R
independent scramblings (R = 16 to 32) so that each level's variance can be
estimated. N_l grows by doubling the level with the largest V_l / C_l
(Giles & Waterhouse 2009).

**Randomisation: the digital shift, unless a measurement says otherwise.**
Owen's nested scrambling has a better variance rate on smooth integrands in
theory (Owen 1997), but its hash-based version (Burley 2020, `owen_scramble`,
`mc_sobol_owen`) was measured against the digital shift on the 42 library
scripts over 200 seeds (WP 19 §12): no consistent gain, and the verdict
flipped with the number of points for the same product. P5 measures both on
the multilevel estimator with the same protocol, and a true Owen scrambling
(random bits per tree node) if §5's P1c gets to it.

What to expect, from Giles & Szpruch 2012 §8: QMC cuts the variance on the
coarse, low-dimensional levels; the finest levels have little low-dimensional
content and gain little. With β > γ (Milstein) the cost sits on the coarse
levels and Giles & Waterhouse measured about ε^-1.5 instead of ε^-2 on a
European call; with β ≤ γ (Euler on local vol) the gain is unlikely. P5 is
therefore measured on the Milstein local-vol case first.

The finest level's dimension (steps × factors) stays below the Sobol
generator's 21 201 dimensions (`kMaxDimension`); beyond, the remaining
dimensions are pseudo-random (a padding the engine states in its
diagnostics).

Acceptance: measured complexity slope of MLQMC below MLMC's on the Milstein
local-vol Asian and vanilla; same price within error.

### 9.1 P5 done (2026-11-12)

`engines/mc/mlqmc.hpp`: `simulate_mlqmc`. P4's levels and coupling
(`LevelSampler`, whose sampling and evaluation are now separate), each level
drawing points of R = 32 randomised Sobol sequences of its fine dimension,
through a Brownian bridge on the fine grid (`BridgedGaussians` from
`brownian_layout()`); the level's estimate is the mean of its replicate
means, its variance their sample variance over R. N_l starts at 16 points a
replicate and doubles on the level with the largest V_l / (C_l N_l) until
sum V_l <= eps² / 2; the bias test is P4's. A level that needs more draws
than the 21 201 Sobol dimensions is refused (`InvalidInput`), and the
script engine's opt-in then falls back to MLMC and says so: the padding with
pseudo-random dimensions of the design is not done. **Done since 2026-12-17 (§ #707): past
21 201 coordinates the points are padded with Philox, and no level is
refused for its dimension.**

The opt-in of P4c (`mc_mlmc_eps`) now runs multilevel QMC when the sampler
is Sobol (the default) and MLMC when it is pseudo-random.

Measured, one thread, Milstein local vol, cost in model steps:

| Case | eps | MLMC cost (time) | MLQMC cost (time) | Slopes, MLMC / MLQMC |
|---|---|---|---|---|
| Toy skewed grid (5 strikes, 80 % to 10 % vol), vanilla K = 95 | 0.005 | 3.2e8 (21.6 s) | 1.5e7 (0.89 s) | −2.07 / −2.11 |
| Same toy grid, Asian on 12 monthly fixings | 0.005 | 1.5e8 (14.6 s) | 9.8e6 (0.70 s) | −2.05 / −2.17 |
| Smooth surface (σ linear in S), vanilla | 0.0025 | 5.0e9 (306 s) | 6.8e6 (0.41 s) | −2.00 / **−1.01** |

(slopes over eps = 0.04 … 0.005, and 0.02 … 0.0025 for the smooth surface;
prices equal within error in every row.)

Acceptance: met on the smooth surface (slope −1.01 against −2.00, better
than Giles & Waterhouse's ~−1.5); not met on the toy skewed grid (5 strike
nodes, extreme skew), where MLQMC is a constant 15–25× cheaper than MLMC
with the same slope.

### 9.2 Measured on SPY's production grid (2026-11-12)

The grid the API calibrates (`market_snapshot.local_vol_market`, snapshot of
2026-11-11): SVI slices through Dupire, sampled on 100 strikes x 50
maturities, spot 759.8. One-year ATM call and a 12-fixing monthly Asian,
monthly level 0, one thread.

**The interior bilinear kinks are not the problem.** The jump of S ∂σ/∂S
from one strike node to the next is 0.02–0.03 at 6 months and 1 year, 0.14
at 3 months. **The strike grid's edges are.** It covers only 608–848, −20 %
to +11 % of the spot (the configured ±0.6 log-moneyness is cut to the quoted
range); at its left edge σ_loc is already 36–53 % with S ∂σ/∂S between −1.1
and −2.3, and the flat extrapolation beyond drops that slope to 0 -- a large
kink many one-year paths cross.

| | beta, log-Euler | beta, Milstein |
|---|---|---|
| Vanilla | 0.85 | **0.41**, level variances erratic (49, 77, 586, 19, 24): heavy tails |
| Asian | 1.04 | 0.91 |

Milstein's term ½ σ (S ∂σ/∂S) dt (z² − 1) is large where the slope is steep
and switches off past the edge, so fine and coarse paths on either side of it
get very different corrections: **on market grids Milstein makes the coupling
worse**. With it, MLQMC lost its advantage on the vanilla (cost 2.8e7
against MLMC's 1.25e7 at eps = 0.2) and its prices drifted from MLMC's by
1.5–2 standard errors. With log-Euler:

| Log-Euler, SPY | MLMC | MLQMC | Slopes, MLMC / MLQMC |
|---|---|---|---|
| Vanilla, eps = 0.1 (0.19 % of the price) | 1.9 s | **0.22 s** | −1.58 / −1.22 |
| Asian, eps = 0.1 | 7.2 s | **1.2 s** | −2.01 / −2.05 |

Prices agree within error throughout. On the vanilla the levels stop at 2
(weekly steps): SPY's time-step bias is below eps / sqrt(2) there, most of
the gain is QMC's.

Conclusions: (1) for market grids, MLQMC with log-Euler (6–9× over MLMC);
Milstein stays opt-in and is not advised there, said in the API's
description; (2) the narrow, flat-extrapolated strike range is a property of
the local-vol calibration, not of MLMC, and affects every local-vol price
whose paths leave it: a smooth extrapolation of σ_loc beyond the quoted
strikes (continuous slope, decaying to flat) would serve both, to decide
with the calibration's owner; (3) β = 2 needs a σ smooth across the paths'
range, as the smooth surface showed.

Owen's hash scrambling against the digital shift: no consistent gain
(costs within a factor 0.3–3 either way across the rows), as WP 19 §12.

Tests (`tests/testMlmc.cpp`): MLQMC equals MLMC within eps and is more than
5× cheaper on the skewed case, its cost slope on the smooth surface in
(−1.5, −0.7), the Sobol dimension limit refused, the script engine's opt-in
on Sobol (MLQMC) and on pseudo-random draws (MLMC).

### 9.3 The local-vol grid's strike band, and the fixes that follow (2026-11-12)

**Why the grid was narrow.** `calibrate_vol_surface` clamped the requested
log-moneyness range (±0.6) to the intersection of what every slice of at
least `min_ttm` was quoted over (commit `803e7e4`, from a real AAPL chain:
a 6-day slice's SVI wing extrapolated to k = 0.6 gave a 600 % vol, since
svi_implied_vol = sqrt(w/T) amplifies a short slice's wing). One range for
every maturity let the narrowest short slice cap the long ones: on SPY a
three-week slice quoted to +8.4 % capped the whole two-year grid there,
while the one-year slices are quoted to +30 %.

**The fix: a band per maturity** (`market/dupire_from_svi`). Each slice is
trusted on its quotes' range (`quoted_band`); each grid maturity's local vol
is computed on the intersection of the two slices it interpolates
(`local_vol_column_bands`), so no SVI wing is read past its quotes; the
grid's strikes span the union of the kept slices' bands; a cell outside its
band, or where Dupire is unstable, takes its column's nearest valid cell
along K (`banded_sources`): flat in the strike within the maturity, never
borrowed from another one (the ring search of `nearest_valid_sources`
copied 50–110 % short-maturity vols into SPY's two-year call wing once that
wing entered the grid). The calendar checks of the slice selection read each
pair's common band. The superbucket rebuilds the same bands from the same
quotes, so its tape replays the same grid. The reach rule
(`reach_std_devs`) is gone with the single range it relaxed. The IV display
grid (`vol_surface.svi_implied_vol_grid`) leaves out what lies outside the
bands of the two slices it interpolates.

SPY (snapshot of 2026-11-11, spot 757.1): grid k in [−0.425, +0.275]
instead of [−0.367, +0.084]. One-year vanillas against the SVI market (GPU,
Sobol, 1e6 paths, daily steps), with the same grid made flat past +8.4 % to
stand for the old one:

| | SVI market | New grid | Old-style capped grid |
|---|---|---|---|
| Put 80 % | 9.919 | 9.890 (−0.03) | 9.872 (−0.05) |
| Put 90 % | 17.372 | 17.457 (+0.09) | 17.426 (+0.05) |
| Call 100 % | 54.021 | 54.181 (+0.16) | 54.092 (+0.07) |
| Call 110 % | 13.681 | 13.759 (+0.08) | 13.161 (**−0.52**) |
| Call 120 % | 7.075 | 6.956 (−0.12) | 3.581 (**−3.49, −49 %**) |

**MLMC's bias test reads three corrections** (`mlmc_detail::
remaining_bias`, Giles's later code): max over the last three correction
levels of |Y_l| / r^(L−l), over r − 1. The two-level test stopped at level 2
on SPY (corrections 1.06, 0.12, then 0.03–0.06) with about twice its bias
target. On the new grid, against a 8064-steps-a-year GPU reference of
54.071 ± 0.004:

| eps | MLMC (finest level, error) | MLQMC (finest level, error) |
|---|---|---|
| 0.2 | 6, −0.20 (1.4 se) | 6, +0.00 |
| 0.1 | 6, +0.09 | 7, +0.05 |
| 0.05 | 7, +0.02 | 8, −0.01 |

every estimate within its target, at the price of finer levels (MLQMC
11 s at eps = 0.1 on one thread: QMC gains little on the fine,
high-dimensional levels). beta on the new grid: log-Euler 0.98, Milstein
1.25 (0.41 before; still irregular, the advice against it stands).

**The scripts' default steps** (`ScriptRequest.steps_per_year`, not sent by
the front end): 52 → 252. The same call is 0.57 above its fine-step limit at
52 steps a year, 0.13 at 252, 0.017 at 2016, against a Sobol standard error
of 0.005: the displayed error does not include this bias. 252 removes most
of it at ~5x the cost of 52; a discretisation-bias estimate shown next to
the standard error (two step counts on common Sobol points) would make the
displayed error defensible, left to decide.

### 9.4 Multilevel by default, and the bias shown (2026-11-12)

Decided by the maintainer: the scripting API runs multilevel Monte Carlo by
default and returns the discretisation bias of every Monte-Carlo price.

- **Default** (`ScriptRequest.mlmc = "auto"`): MLQMC (Sobol, the default
  sampler) whenever the script suits it -- local vol, one payoff, no early
  exercise, no AAD greeks -- to a root-mean-square error of
  `mlmc_rel_eps` = 0.2 % of the price (`MlqmcSettings::rel_eps`, the target
  following the running estimate, floored at 1e-5 of the spot so that a
  worthless option still stops); `mlmc_eps` gives an absolute target
  instead; `mlmc = "off"` the usual engine. The binding keeps everything off
  by default: the other callers of `price_script` (portfolio marks, risk
  profiles, market vega) do not move without a decision.
- **Threads**: each Sobol replicate of a level has its own sampler (models,
  scenarios, payoff state) and runs as a task on the pool; its sum
  accumulates in point order, so the bits are the same on any number of
  threads (tested on 1 and 8). A product without a concurrent payoff state
  stays on one thread.
- **Bias** (`PricingResult::discretisation_bias`, `PricingResponse.
  discretisation_bias`, shown under the price on the scripting page): the
  multilevel run's own estimate of its remaining bias; for a plain run of a
  model that refines its grid (`mc_bias_estimate`, on by default in the
  API), the price with every step halved and the bias as the difference from
  the unhalved run on the same seed (weak order one, about three times the
  cost of one run); 0 for a model simulated exactly between the product's
  dates (Black-Scholes); absent otherwise (Heston, SLV, rough Bergomi: their
  grids do not refine yet; AAD greeks).

SPY through the API service (16 threads, snapshot of 2026-11-12):

| ATM call | Default (MLQMC, 0.2 %) | `mlmc = "off"`, CPU | `mlmc = "off"`, GPU |
|---|---|---|---|
| 1 year | 55.096 ± 0.071, bias ~0.074, 0.64 s | 55.076 ± 0.014, bias ~0.126, 1.47 s | 0.73 s |
| 3 months | 23.571 ± 0.032, bias ~0.016, 1.11 s | 23.666 ± 0.003, bias ~0.057, 0.61 s | 0.13 s |

The multilevel standard error is larger by design (half the mean-square
budget goes to the bias); the plain run's small ± now sits next to a bias
five to twenty times larger, which the page shows. Left: MLQMC on the GPU
(P6), which would make the default as fast as the plain GPU route; Heston and
SLV refinement, so that their bias is estimated too.

### 9.5 The stochastic-volatility models refine; multilevel stays for local vol (2026-11-13)

- `set_refinement` on Bates (Heston is Bates with lambda = 0; with jumps it
  refuses any r > 1: their draws would couple poorly, §8.3), SLV and SABR.
  Rough Bergomi does not refine: its hybrid scheme has a Volterra kernel on a
  fixed daily grid, and coupling two of its levels is a research question,
  not a refinement.
- The coupling now carries a step's non-Brownian draws (Bates's jump count
  and size, unused at lambda = 0): the coarse step takes its last fine
  step's, which keeps every level's law exact.
- `ISimulationModel::exact_between_dates()`, true for Black-Scholes (one and
  several assets) only: the bias reported as 0 is now a model's declaration,
  not inferred from its grid (rough Bergomi exposes the product's dates but
  steps on a grid of its own; the inference reported it exact).

Measured on SPY through the API (16 threads), one-year contracts:

| | Multilevel (MLQMC, 0.2 %) | Plain, bias estimated |
|---|---|---|
| Call, Heston | 62.343 ± 0.085, bias ~0.054, 12.5 s | 62.200 ± 0.063, bias ~0.174, 1.8 s |
| Call, SLV | 54.948 ± 0.071, bias ~0.052, 59.5 s | 55.358 ± 0.089, bias ~0.428, 2.0 s |
| Weekly up-and-out call, auto (SLV) | 23.270 ± 0.030, bias ~0.031, 163 s | 23.320 ± 0.072, bias ~0.174, 1.8 s |

The two agree (SLV call: 55.36 − 0.43 ≈ 54.93 against 54.95), and the
plain run's bias is large -- five times its standard error on the SLV call.
But MLQMC is far too slow on these models: its correction levels keep as
many points as level 0, so their variance hardly decays -- the variance's
full truncation and the leverage's staircase in T couple fine and coarse
paths poorly. Hence `ScriptRequest.mlmc`: "auto" (the default) runs
multilevel under local vol only, where it was measured fast; Heston and SLV
get the plain engine with their bias estimated and shown; "on" forces
multilevel on any model that refines.

Left when written: a better-coupled scheme for the variance and a leverage
interpolated in T, to make multilevel pay under Heston and SLV -- measured
since, and bounded by the calibration itself: §9.6. P6 for speed: §10.

### 9.6 Why multilevel cannot pay under SPY's Heston: the Feller ratio (2026-11-13)

§9.5 left "a better-coupled scheme for the variance" as the way to make
multilevel pay under Heston and SLV. Measured before writing one, on the
calibration production serves (SPY, snapshot of 2026-11-12: v0 0.0189,
kappa 9.16, theta 0.0365, xi 2.06, rho −0.62; one-year call, target 1 % of
the price, CPU):

| | beta (decay of the corrections' variance) | Levels | Time |
|---|---|---|---|
| Heston, MLMC | 0.21 | 0..2 | 11.5 s |
| Heston, MLQMC | 0.24 | 0..4 | 5.2 s |
| SLV, MLMC | 0.24 | 0..2 | 17.3 s |
| SLV, MLQMC | 0.90 (three levels, noisy) | 0..2 | 2.1 s |

Multilevel needs beta close to 1 to beat plain Monte Carlo and above 1 to
reach its eps^-2 cost. A beta of 0.2 is not the full-truncation Euler step's
doing. These parameters break the Feller condition by a wide margin:
delta = 4 kappa theta / xi^2 = 0.31 (Feller needs delta >= 2), so the
variance sits at zero much of the time, where its square-root diffusion is
not Lipschitz. For the CIR process in that regime:

- no scheme that reads the Brownian path at equidistant points converges
  strongly faster than order delta / 2 (Hefter & Jentzen, *On arbitrarily
  slow convergence rates for strong numerical approximations of
  Cox-Ingersoll-Ross processes and squared Bessel processes*, Finance and
  Stochastics 23, 2019);
- the truncated Milstein scheme reaches min(1/2, delta / 2) up to an epsilon
  (Hefter & Herzwurm, *Strong convergence rates for Cox-Ingersoll-Ross
  processes -- full parameter range*, J. Math. Anal. Appl. 459, 2018).

Order delta / 2 = 0.16 in L1 means a variance decaying as about
2^(−0.31 l): what we measure. An implicit or Milstein variance step would
change the constant, not the rate; QE (Andersen 2008) is not driven by
Brownian increments at all and has no natural coupling between levels. So:

- **Time-step multilevel stays off under Heston and SLV** (`mlmc = "auto"`
  is local vol only, §9.5), and this is a property of the calibrated
  parameters, not a gap in the engine. It would pay on a calibration that
  respects Feller (delta >= 2), which SPY's smile does not give (#146).
- What remains improvable is the **bias of the plain run** (0.17 to 0.43 on
  a price of 55 to 62, estimated and shown since §9.5): a QE variance step
  has a far smaller weak error at the same number of steps. That is a
  change of scheme on the CPU, the GPU and their derivatives, and moves
  every Heston and SLV price: a decision for the maintainer, outside
  multilevel.
- The leverage interpolated in T (§9.5) would smooth SLV's levels, which
  the Heston factor underneath bounds all the same: not pursued.

## 10. P6 — Multilevel on the GPU

Levels map onto the segments of `run_logical_block_segments` (WP 19, lot G3):
each level is reduced by its own tree, all levels fill the device at once,
and the pilot and correction rounds of the adaptive algorithm are launches.
Bits identical on one or two cards, CPU = GPU within error.

Acceptance: §11's P6 column; `GpuTwoCardsTest`-style test for MLMC.

### 10.1 P6 done: multilevel QMC on the GPU, with no new kernel (2026-11-13)

**Why first.** Production runs the API on two CPUs (`docker-compose.prod.yml`),
not the 16 threads of §9.4's measurements: the default local-vol route took
2.0 s (SPY one-year at-the-money call) to 12 s (the 120 % call) there.

**Departure from the plan above.** No kernel prices a fine and a coarse path
together. A level is **two ordinary Sobol runs** of the script's compiled
kernel (P1b), one on the fine grid and one on the coarse grid, on the same
points; replicate b's sample of the correction is the difference of its two
means. What couples them is the tables alone
(`mc::coupled_sobol_tables`, `engines/mc/sobol_bridge_host.hpp`):

- the fine grid's Brownian bridge is built in a **nested order**: its first
  n_c variates construct W on the coarse dates with the coarse bridge's own
  indices and weights, the n_c others fill each coarse step's midpoint;
- the coarse run reads the first n_c × factors coordinates of the same
  randomised sequences (Joe-Kuo directions and digital shifts are prefixes).

Point p of replicate b therefore gives both grids the same Brownian path, as
`LevelSampler` does by summing increments. The estimator is P5's
(`simulate_mlqmc_levels`, the adaptive loop now written on an `IQmcLevel`:
the CPU's `QmcLevel`, the GPU's `GpuQmcLevel` in
`src/engines/mc/script_engine.cpp`), with the CPU's keys per level and
replicate. Every existing property of a GPU script run carries over: the
compiled kernel, the logical-block reduction, the same bits on one or two
cards.

Limits, each said in the diagnostics:

- levels start at 1024 points a replicate (16 on the CPU): a launch has a
  fixed cost. (A level whose points grew was first run again from its first
  point; §10.3 removed that.)
- draws that are not Brownian increments (a jump's) do not nest: refused,
  the CPU runs;
- what the device cannot step (Milstein, a model without `describe_device`)
  stays on the CPU on `device = "auto"` and is refused on `"gpu"`. (Bridge
  survivals were in this list until WP 27 §14.12, 2026-11-16: the generated
  kernels compute them under Black-Scholes and local vol, multilevel
  included -- checked 2026-11-24, an up-and-out call under local vol priced
  by multilevel QMC on the GPU at 3.1453 ± 0.0043 against 3.1438 ± 0.0043 on
  the CPU.)
- **the API's default** (maintainer, 2026-11-13): a script request that
  names no device (`ScriptPricingInputs.device`, now optional) runs a
  multilevel price on `"auto"` -- the GPU when the server has one -- and
  every other run on the CPU as before; a named device is obeyed. The
  scripting page starts with no device picked and says so.

Tests: `tests/testMlmc.cpp` (host, in the CI): every coarse increment is the
sum of its two fine ones to 1e-12 on an uneven two-factor grid, the fine
draws stay independent N(0, 1), the coarse bridge is the coarse grid's own,
grids that do not nest are refused. `tests/gpu/testGpuMlqmc.cpp`: under a
flat surface the estimated bias is below 1e-10 (two runs on unrelated points
would leave noise); GPU = CPU within the target on a call and a 12-fixing
Asian; the same bits on one or two cards; Milstein refused on `"gpu"`, on the
CPU with the reason on `"auto"`.

Measured on SPY through the API (snapshot of 2026-11-12, rate 4 %, one-year
contracts of the script library, target 0.2 % of the price, warm kernel
cache, one V100; the request's time, calibration read included):

| | GPU multilevel | CPU multilevel, dev (16 threads) | CPU multilevel, production (2 CPUs) | Plain GPU, no bias estimate |
|---|---|---|---|---|
| Call 100 % | 56.087 ± 0.078, bias ~0.060, **0.38 s** | 56.160 ± 0.070, bias ~0.070, 1.95 s | 2.0 s | 56.217 ± 0.035, 0.15 s |
| Call 120 % | 12.633 ± 0.018, bias ~0.012, **0.32 s** | 12.646 ± 0.017, bias ~0.011, 2.26 s | 12.1 s | 12.664 ± 0.034, 0.17 s |
| Arithmetic Asian | 33.137 ± 0.043, bias ~0.026, **0.51 s** | 33.202 ± 0.040, bias ~0.047, 0.75 s | | 33.242 ± 0.014, 0.19 s |

The GPU launches themselves take about 0.15 s of each request (the 120 %
call: 12 launches of 3 to 37 ms); the first request of a script pays the
kernel's compilation once (WP 27 L1b removes it).

Left: multilevel under Heston and SLV stays a matter of coupling (§9.5), not
of device.

### 10.2 The risks of a multilevel price (2026-11-13)

Before: a request for AAD greeks dropped multilevel ("not available under
AAD"), and both the scripting page and the workbench ask for greeks by
default -- from the site, the multilevel route was only reached with the
greeks off.

The multilevel price is a sum of expectations, so each risk is the sum of
its levels' risks: the pathwise derivative of the fine payoff minus that of
the coarse one on the same Brownian path (Burgos & Giles 2012). With §10.1's
design this is the same run with another kernel: each launch is the GPU's
per-path adjoint (WP 19 lot G3, local vol) instead of the price kernel, fine
then coarse, and a replicate's sample of a level's risks is the difference of
its two rows (`simulate_script_aad_mlqmc_gpu`; `ScriptAdjointGpuResult` now
returns each replicate's price and risks). A risk's error is the spread of
the replicates, summed over the levels. The points per level follow the
price's target: the risks get an error, not a target of their own.

- GPU, local vol, Sobol. On the CPU, under another model, or for a script the
  device cannot take, the risks come from the plain engine as before and the
  diagnostics say why. The other models wait for WP 27's generated adjoint
  (lot L4); a CPU version needs the tape inside `LevelSampler`.
- The API's default device (§10.1) covers it: no device named, local vol,
  greeks by AAD -> `"auto"`.
- A discontinuous payoff's pathwise derivative is as wrong per level as on
  one grid: `fuzzy` applies as before (WP 27 §8 is where it gets exact).

Tests (`tests/gpu/testGpuMlqmc.cpp`): on a flat surface the delta is
Black-Scholes's and the sigma_loc risks add up to its vega; on a skewed one
the price is the price route's to 1e-9 and the delta the central difference
of that price within error; a model without time-step bias is refused with
the reason. API: `test_script_mlmc.py`.

Measured on SPY as in §10.1 (5003 risks: spot, rate, dividend, the 100 x 50
sigma_loc grid), against the plain adjoint at 65 536 points:

| | Multilevel, GPU | Plain adjoint, GPU | Plain adjoint, CPU tape (16 threads) |
|---|---|---|---|
| Call 100 % | 56.087 ± 0.078, bias ~0.060, delta −0.2512 ± 0.0096, **0.69 s** | 56.217 ± 0.035, delta −0.2389 ± 0.0023, 0.30 s | 6.0 s |
| Call 120 % | 12.633 ± 0.018, bias ~0.012, delta −0.0085 ± 0.0017, **0.96 s** | 12.664 ± 0.034, delta −0.0096 ± 0.0012, 0.28 s | 5.8 s |
| Arithmetic Asian | 33.137 ± 0.043, bias ~0.026, delta −0.2541 ± 0.0043, **0.71 s** | 33.242 ± 0.014, delta −0.2568 ± 0.0015, 0.27 s | 6.3 s |

(The library's contracts fix their strike on the spot a week ahead: their
delta is the surface's, small and negative.) The risks agree within their
errors. The multilevel errors are larger on these contracts because the
default target, 0.2 % of the price, asks for fewer points than the plain
run's 65 536: what multilevel adds is the bias, estimated and bounded, not a
smaller statistical error at this target.

### 10.3 A run over a range of points; the directions built once (2026-11-13)

- `SobolTables::first_point` (and `SobolBridgeView`): a run prices points
  first_point .. first_point + n_units − 1 of every replicate. A level that
  doubles its points prices the new half alone and folds it into its means
  and risks. Every GPU script kernel reads the field (0 for every other
  run: the same bits as before). Test: two halves of a Sobol run of 10 000
  points give the whole run's replicate means to 1e-12, on other points.
- `sobol_tables` built a `SobolSequence` per replicate, each recomputing the
  direction integers of every dimension -- 32 times the work for a
  multilevel level. They are built once; the shifts come from
  `SobolSequence::shifts_for` (the constructor's own draws: the same bits).

The requests of §10.1 and §10.2 after both (same prices and errors):

| | Price | Price and 5003 risks |
|---|---|---|
| Call 100 % | 0.35 s | 0.61 s |
| Call 120 % (one level doubles three times) | 0.26 s | 0.81 s |
| Arithmetic Asian | 0.33 s | 0.64 s |

### 10.4 The registry's prices carry their bias (2026-11-13)

The scripting API returns the discretisation bias of every Monte-Carlo price
since §9.4; the registry's script routes (`price_by_script`: the workbench's
local-vol vanilla, barrier, Asian and lookback, and the catalogue under
Black-Scholes) did not. They now ask for it the same way
(`mc_bias_estimate`): a model that steps on a grid is priced with every step
halved and its bias read from the unhalved run on the same points; a model
exact between the dates returns 0 at no cost; a model that cannot refine its
grid returns none. With greeks, the central differences stay on the route's
own grid, beside the priced run. The workbench's result panel shows the
bias under the price, as the scripting page does.

What moves: a local-vol registry price is now the halved-step one (closer to
the limit by about its former bias), at three runs instead of one (§11's
local-vol rows of the first column: 0.008 → 0.023 s for the barrier). Tests
(`tests/testLocalVol.cpp`): the bias is there, positive and small against
the price, the same with and without greeks; the hand-written oracle steps
on the halved grid; a Black-Scholes route returns exactly 0.

## 11. Results

Time to reach a relative standard error of 1e-3 (`benchmarks/perf_matrix.py`;
pseudo-random runs at the number of paths that reaches it, Sobol runs at the
first power of two that does, "≤" when the first try of 16 384 points already
did). "v1" is the tag `v1-pedagogical` plus P0's fixes (`f2a4a48`):
`benchmarks/results/2026-11-11-f2a4a48.json`. CPU rows on one thread. The
reference column is `qm_gpu_reference_bench` (hand-written paths, Philox).

| Product (model) | v1 hand-written, CPU | v1 script, CPU PCG32 | v1 script, CPU Sobol | v1 script, 1 V100 Philox | v1 script, 1 V100 Sobol | Reference, 1 V100 |
|---|---|---|---|---|---|---|
| Vanilla call (BS) | 0.085 s | 0.176 s | ≤ 0.002 s | 0.002 s | ≤ 0.001 s | |
| Arithmetic Asian, 252 fixings (BS) | 29.5 s ¹ | 30.7 s ² | ≤ 0.404 s ² | 0.103 s ² | ≤ 0.050 s ² | 0.023 s |
| Arithmetic Asian, 252 fixings (local vol) | 60.3 s ¹ | 42.7 s ² | ≤ 0.544 s ² | 0.125 s ² | ≤ 0.050 s ² | 0.026 s |
| Up-and-out call, 52 weekly dates (BS) | 5.64 s (23.8 s with Greeks) | 8.25 s | 2.19 s | 0.020 s | 0.011 s | 0.010 s |
| Up-and-out call, 52 weekly dates (local vol) | 9.31 s | 12.2 s | 3.20 s | 0.041 s | 0.010 s | 0.012 s |
| Fixed-strike lookback, 52 weekly dates (BS) | 2.29 s ¹ | 1.96 s | ≤ 0.070 s | 0.009 s | ≤ 0.003 s | |
| Fixed-strike lookback, 52 weekly dates (local vol) | 4.66 s ¹ | 2.91 s | ≤ 0.094 s | 0.010 s | ≤ 0.003 s | |
| Basket call, 3 assets (BS) | 0.724 s ¹ | 0.482 s | ≤ 0.005 s | 0.003 s | ≤ 0.001 s | |
| Worst-of call, 3 assets (BS) | 0.827 s | 1.42 s | 0.011 s | 0.006 s | 0.002 s | |
| Best-of call, 3 assets (BS) | 0.163 s | | | | | |
| Autocall, 4 quarterly dates (BS) | ≤ 0.001 s | | | | | |
| Mountain range, 3 assets, 3 dates (BS) | 0.939 s | | | | | |
| Dispersion swap, 3 assets, 52 dates (BS) | 0.168 s | | | | | |
| Variance swap, 52 dates (BS) | 0.686 s | | | | | |
| Volatility swap, 52 dates (BS) | 0.178 s | | | | | |
| Quanto call (BS) | 0.072 s | | | | | |

¹ timed with the Greeks the engine always computes (pathwise; the Asian also
resimulates for theta). ² daily TARGET dates (~256), not the engine's 252
equal steps. Empty script cells: no script equivalent written yet (P3).

The CPU columns of the reference are not in the table: on one thread its
Philox + Φ⁻¹ gaussians make it slower than PCG32 + Box-Muller engines (§2.2),
so it is not a ceiling there until P1f.

**Today** (2026-11-13, after P1 to P6;
`benchmarks/results/2026-11-13-699a1e2.json`, run on that commit plus §10.4
and the two fixes below). The first column is no longer a hand-written
engine: since P3 the registry's route is the script engine with Sobol, on the
GPU when present, and it estimates its bias (§10.4).

| Product (model) | Registry route | Script, CPU PCG32 | Script, CPU Sobol | Script, 1 V100 Philox | Script, 1 V100 Sobol |
|---|---|---|---|---|---|
| Vanilla call (BS) | 0.002 s | 0.187 s | 0.001 s | 0.002 s | 0.002 s |
| Arithmetic Asian, 252 fixings (BS) | 0.101 s | 27.5 s | 0.077 s | 0.055 s | 0.043 s |
| Arithmetic Asian, 252 fixings (local vol) | 0.079 s | 42.4 s | 0.098 s | 0.060 s | 0.041 s |
| Up-and-out call, 52 weekly dates (BS) | 0.005 s | 7.77 s | 0.169 s | 0.006 s | 0.006 s |
| Up-and-out call, 52 weekly dates (local vol) | 0.023 s | 12.5 s | 0.286 s | 0.011 s | 0.006 s |
| Fixed-strike lookback, 52 weekly dates (BS) | 0.016 s | 1.91 s | 0.009 s | 0.002 s | 0.002 s |
| Fixed-strike lookback, 52 weekly dates (local vol) | 0.023 s | 3.04 s | 0.015 s | 0.003 s | 0.002 s |
| Basket call, 3 assets (BS) | 0.018 s | 0.418 s | 0.002 s | 0.002 s | 0.002 s |
| Worst-of call, 3 assets (BS) | 0.001 s | 1.18 s | 0.002 s | 0.003 s | 0.002 s |
| Best-of call, 3 assets (BS) | 0.001 s | | | | |
| Autocall, 4 quarterly dates (BS) | 0.001 s | | | | |
| Mountain range, 3 assets, 3 dates (BS) | 0.002 s | | | | |
| Dispersion swap, 3 assets, 52 dates (BS) | 0.006 s | | | | |
| Variance swap, 52 dates (BS) | 0.002 s | | | | |
| Volatility swap, 52 dates (BS) | 0.002 s | | | | |
| Quanto call (BS) | 0.044 s | | | | |

Against v1: the routes the site uses went from seconds to milliseconds
(Asian under local vol 60.3 s → 0.079 s, up-and-out under local vol
9.31 s → 0.023 s, mountain range 0.939 s → 0.002 s); the CPU Sobol script
route is 5 to 13 times faster on the path-dependent products (batched
interpreter, AS 241).

**A regression this run found, and its fix.** The first run of the day had
the CPU PCG32 column 9 to 22 % *slower* than v1 at the same paths and the
same prices (Asian BS 30.7 → 36.2 s, lookback BS 1.96 → 2.37 s). Timed commit
by commit on a 52-date lookback (800 000 paths, one thread): 1.83 s at v1,
2.20 s after P1a, 2.36 s after P2a, 2.32 s today. Two causes, both fixed:

- the PCG32 loop was the one route left on the path-by-path interpreter
  (P1a batched Philox and Sobol only), and its code got slower when the
  engine's function grew around it. It now feeds the batched interpreter
  like a Sobol sequence does (`batch_path` / `flush_batch`: the payoffs
  added in the same order);
- since P2a the Black-Scholes model resized every event's survival vector on
  every path, barrier or not. It now touches it only for an event that has
  one (`allocate_scenario` sized it already).

After both: 1.80 s on the lookback, below v1, and the nine PCG32 prices of
the matrix identical to v1's to 17 digits. The table above is the run after
the fix. Lesson for the method (`hpc-finance`): the matrix compares
*columns*, so a route nobody was optimising was not watched; rerun it at the
end of each lot, not only its own bench.

## 12. Risks and open decisions

- **Precision and bias (decided 2026-11-11).** More paths reduce the
  statistical error, never a bias: an approximation that shifts every draw
  (a cheaper Φ⁻¹, reduced precision) is not paid back by simulating more.
  Rule: what changes neither precision nor bits is free (not inlining,
  per-event tables, compilation); another *full-precision* algorithm (e.g.
  Wichura's AS 241 PPND16 for Φ⁻¹) is allowed after a check against
  high-precision reference values; a genuinely approximate function enters
  only inside MLMC with its correction level (§8.7), never in the main
  estimator alone. The maintainer wants it explored there: MLMC exists to
  make such experiments safe.
- **Runtime compilation in production.** NVRTC must be in the runtime image
  (static `libnvrtc_static` exists since CUDA 11.5: check Debian's
  `nvidia-cuda-toolkit` 12.4 ships it). A CPU code generator would need a C++
  compiler in the image: decided at P1's decision point.
- **Bits and FMA.** Generated code must not contract across operations the
  interpreter keeps separate (`--fmad=false`, `-ffp-contract=off`). Done for
  the GPU script kernels in P1b, both sides: allowing FMA again (5–7 %) means
  giving up the same-bits test between compiled and interpreted scripts.
  **Decided otherwise on 2026-11-16 (maintainer)**: CPU and GPU, and the
  compiled and interpreted scripts, no longer need the same bits -- prices
  within 1e-12 relative, risks within 1e-10, on the same draws; one
  configuration stays deterministic run to run (the API's replays). The
  optimisations set aside for the bits come back one by one, measured (§14).
- **Wheel size.** NVRTC and nvJitLink are linked statically (P1b): the GPU
  wheel grows by their size. Loading them with `dlopen` from the toolkit's
  shared libraries would avoid it, at the price of shipping those in the
  image.
- **Greeks.** Moving products to scripts moves their greeks from bump to AAD:
  the displayed values change within their error. Said in every P3 pull
  request.
- **Exercise.** Early exercise runs on the tree evaluator only today
  (`scripted_product.hpp`): Bermudan scripts stay on it until the bytecode
  handles `exercise()`. **Threads since 2026-11-16**: the tree evaluator has
  a per-thread copy (`ScriptedProduct::TreeState`), so a script with
  exercise() prices and takes its tape's risks on every thread, the same
  bits on any number of them. A monthly Bermudan put under local vol (252
  steps a year, 200 000 Sobol points, two threads): price 6.9 → 4.4 s, price
  and AAD risks 25.4 → 13.3 s (it was over the API's 20 s); the exercise
  rule's fit stays on one thread. The bytecode, the batched interpreter and
  the GPU still have no exercise(). **Since 2026-11-17 it compiles (§15)**: the scalar and the batched interpreter, the pilot included; the GPU is what remains.
- **Sobol dimension.** ~~The finest MLQMC level is capped by 21 201 dimensions
  (§9).~~ Padded past them since § #707.
- **GPU memory.** The LLM of the scripting assistant shares both cards
  (13 to 14 GB of 16 when loaded): the benchmarks note what was free, and the
  GPU tests that fail with `out of memory` while it is loaded are an
  environment limit, not a regression.

## 13. Eight units per thread (2026-11-16)

Measured on the maintainer's request, then adopted by them: the logical
block's units per thread (`LogicalBlocks::kUnitsPerThread`) from 16 to 8,
so a block is 2 048 units. At 200 000 paths a 4 096-unit block left the
generated adjoint with 49 blocks for 80 SMs (0.31 wave, Nsight Compute).
One V100, ms, 16 → 8 (→ 4):

| | 200k paths | 1M paths |
|---|---|---|
| local vol adjoint (4 scripts, 363 risks) | 61-100 → 67-109 (→ 101-164) | 425-748 → 241-394 (→ 282-451) |
| Heston tangent | 20.7-25.7 → 20.9-25.9 | 97-122 → 51-64 |
| SLV adjoint | 71-88 → 51-64 | 222-366 → 159-211 |

The price kernels (`perf_matrix.py`, GPU columns) 5-15 % faster; the CPU
columns unchanged (same prices); the exposure engine at 2M paths 0.72 →
0.74 s on one card, 0.58 → 0.40 s on two. Local vol's adjoint at 200k is the
one case slower (about 8 %); every GPU result keeps being the same bits on
one or two cards, and its last bits change once (the tree's shape).
`mc::stratum_of`, which hard-coded the 4 096-unit block, now reads the
constants.

## 14. The optimisations set aside for the bits, measured again (2026-11-16)

With CPU and GPU no longer held to the same bits (§12), each optimisation set
aside for them is measured again and kept only if it pays.

- **FMA contraction in the GPU script kernels** (`--fmad=true`, and plain
  operators instead of `__dadd_rn` / `__dmul_rn` in the generated code):
  **no gain, not kept.** `qm_script_jit_bench` (one V100): compiled scripts
  6.31 / 12.03 / 15.98 / 28.55 / 3.53 ms before, 6.33 / 12.05 / 15.95 /
  28.51 / 3.67 after; `qm_gpu_risk_bench 1000000 gpu` (three runs):
  local-vol adjoint +1-3 %, SLV +8 % (134 → 146 ms), Heston unchanged. The
  kernels are instruction-cache bound (§2.2): fusing operations does not
  shorten them, and the 5-7 % P1b measured has since been taken where it
  pays by `mul_add` in Φ⁻¹ (P1h). The compiled-against-interpreted tests now
  check the tolerance anyway (`GpuScriptJitTest.*WithinTolerance`).
- **FMA and AVX2 on the CPU** (the wheel built for x86-64-v3, the server's
  ISA, instead of the baseline x86-64): **not kept.** `perf_matrix.py
  --no-gpu`, same machine, back to back: the Sobol script routes unchanged
  (0.97-1.03), the PCG32 ones 5-28 % slower (basket 0.41 → 0.52 s, worst-of
  1.27 → 1.56 s), one hand-written engine faster (barrier under local vol
  0.079 → 0.046 s); rough Bergomi's price 6.60 → 5.68 s on two threads, its
  AAD unchanged. Prices moved by at most 6.5e-16 relative. Mixed, slower
  where the routes are the site's: the baseline ISA stays.
- **The gradient row buffered per grid cell in the GPU adjoint** (tried and
  reverted on 2026-11-16 under the bits rule, #239): **kept, for local vol.**
  The C¹ grid's step reaches eight nodes, whose read-modify-writes in the
  thread's global gradient row dominated; consecutive steps mostly share a
  cell, so the nodes' adjoints are summed per thread and written when the
  cell changes. The pending nodes exist in the local-vol kernels only (a
  generated constant, `qm_vol_grid`, folded at link time): with them in
  every kernel SLV was 13 % slower. One V100, `qm_gpu_risk_bench`, ms
  (four scripts, 363 risks): 200k paths 132 / 183 / 232 / 181 → 108 / 135 /
  179 / 141; 1M paths 497 / 640 / 800 / 655 → 337 / 403 / 528 / 453; SLV
  and Heston unchanged; the tape matched to 1e-15 as before (the sum is
  reassociated, within the tolerance; deterministic run to run).
- **CUDA's own Φ⁻¹ on the device** (`normcdfinv`, libdevice, a few ulps),
  where AS 241 ran on both sides for the bits: **kept.** `qm_script_jit_bench`
  (one V100, compiled scripts, ms): barrier BS 6.28 → 4.89, barrier LV
  12.02 → 10.55, Asian BS 15.51 → 11.30, Asian LV 28.48 → 24.84, autocall
  3.61 → 3.08 (12-27 %); the GPU suite passes unchanged (its CPU/GPU checks
  already had tolerances); the host keeps AS 241.
- **Reassociating rough Bergomi's far-field sums** on the CPU: not done --
  they already run as eight independent chains per path (§ WP 26 rough
  Bergomi), and only an FFT would change their order of cost, for at most
  about 12 % of that model's path.

### § #741 — No FMA contraction under `-march=native` (2026-12-17)

The `release` preset (`QM_NATIVE_ARCH=ON`, the benchmarks' build) compiled
with `-march=native` and GCC's default `-ffp-contract=fast`: on the server's
CPU, which has FMA, GCC fused `a * b + c` wherever it saw one, and not the
same way in every inlining context. 11 tests that hold the IR to the
bytecode's or the hand-written paths' bits failed there
(`ScriptIr.EveryLibraryScriptComputesTheBytecodesBits`, `ScriptIrPath.*`,
`ScriptIrExercise.*`; 51 of the 62 `ScriptIr*` / `ScriptBytecode*` tests
passed). Located from the disassembly of `tests/testScriptIr.cpp`'s object:

- `mc::last_step_black` (`lastStepDigital`, `lastStepPut`, the bytecode's
  `LastStep`): `d1 = log(F / K) / sd + 0.5 * sd` became one FMA and the put's
  `K N(-d2) - F N(-d1)` an FMS, while the IR lowers the same formula
  (`src/scripting/ir.cpp`) into separate operations, each rounded (the
  phoenix autocall's 10 mismatches, crisp and fuzzy);
- the local-vol grid's Hermite weights and bilinear time interpolation
  (`models/equity/path_steps.hpp` 216-221, 311; `scripting/ir_grid.hpp`) and
  the model steps, inlined in `ir::run_block` and in the hand-written paths
  with different fusions (the `ScriptIrPath` / `ScriptIrExercise` tests);
- the fuzzy blends (`degree * a + w1 * c`) happened to fuse the same way in
  both interpreters.

Compiling `testScriptIr.cpp` alone with `-ffp-contract=off` (library
unchanged) made the first test pass, which places the cause in the inlined
header code. **The fix:** `-ffp-contract=off` beside `-march=native`
(`CMakeLists.txt`, PUBLIC on `quantModeling`), so every operation rounds as
on the baseline ISA. `std::fma` in the IR would have been the wrong
direction: production (`-march=x86-64`, the `default` and `cuda` presets,
the wheel, the image) has no FMA instruction and must not emulate one
(`utils/fused.hpp`). The `default` / `cuda` flags do not change (checked on
their `compile_commands.json`: `-march=x86-64` on all 379 commands, no
`-ffp-contract`), so no production number moves.

**Cost** (release preset, one pinned thread, same machine, before / after
alternated, three runs; minimum of the runs, a quiet machine):
`qm_script_cpu_bench 20000` hard 115 / 239 / 581 / 1183 / 54 ms →
119 / 238 / 606 / 1190 / 57 ms (barrier BS / barrier LV / Asian BS / Asian
LV / autocall: 0 to +4 %), fuzzy 0 to +4 % as well; `qm_script_ir_adjoint_bench
20000`: tape and IR adjoint 0 to +5 % on local vol, Black-Scholes and
Heston within the run-to-run noise; `qm_reference_bench` (the hand-written
reference paths, P0) +3 to +12 % (barrier BS 4.08 → 4.53 s, Asian BS 11.05
→ 12.37 s). That is the gain FMA would give on an FMA build, which
production does not use (§14: the x86-64-v3 wheel was not kept). The
release preset's timings now measure production's arithmetic.

## 15. Early exercise in the bytecode (#282, 2026-11-17)

Scripts with `exercise()` / `call()` ran on the tree evaluator only: the
pilot, the pricing pass and the tape's risks (§12). They now compile, and
run on the scalar interpreter (prices and the tape) and on the batched one
(prices).

**One instruction.** `Exercise a b`: pops `a` regressors (none in the script:
the event's spots, which the compiler pushes), decides for event `b`, and
pushes 1 / 0 on the value stack -- a crisp degree on the degree stack in
fuzzy mode, as `FuzzyEvaluator` does. The machine carries what
`Evaluator::exercise` carries: the right exercised or not, the last event
that decided (a second decision in one event is the tree's error, raised
after the path), and the mode -- the fitted rule, or the pilot's two
branches (never; at one event) with a log of the decisions reached.

**The rule as flat data.** `ExerciseView` holds one `ExerciseRule` per event
(means, scales, the box of issue #228, the monomials' exponents and
coefficients) and `exercise_decide` repeats `ExercisePolicy::decide`
operation for operation; `ScriptedProduct::set_exercise_policy` flattens the
rule. No pointer to host structures, so the same function can run on the
device (step 3).

**The batched interpreter.** Each active lane decides on its own regressors
and keeps its own state (a bit of `exercised`, its last event); a lane that
does not reach the instruction (masked by an `if`) is left alone, as its
path is on the scalar interpreter.

**The pilot too.** With the pricing pass compiled, the pilot became most of a
request: it runs the script once without exercising and once per decision
reached, restarted at that event. `exercise_pilot` now does those runs on
the machine (the variables and the payoff saved at the start of each event);
the regression itself is unchanged.

**Routing.** Before a rule is set the script still goes to the tree
evaluator, which refuses it and says what to call. More than 8 regressors
(`kMaxExerciseRegressors`) stay on the tree evaluator. No IR is lowered for
these scripts, and `script_gpu_unsupported` says so: the GPU is step 3.

**Same bits.** Tree evaluator against bytecode, the pilot included, on five
scripts (a Bermudan put with two regressors, `exercise()` without argument,
a chooser, an issuer's `call()` nested in an `if` before a smoothed
condition, a negated decision in a conjunction), hard and fuzzy: the price
and its error (`Lsm.TheBytecodeDecidesAsTheTreeEvaluatorBitForBit`), the
tape's risks (`TheBytecodesTapeRisksAreTheTreeEvaluators`), path by path
against batched against a pool with a partly filled batch
(`TheBatchedInterpreterDecidesLaneByLane`), and the two errors kept.

**Measured** (one thread, the server, a monthly Bermudan put under
Black-Scholes, two regressors; prices and risks identical to the last bit):

| | tree evaluator | bytecode |
|---|---|---|
| pilot, 50 000 paths: the script's runs | 0.758 s | 0.187 s |
| fit (pilot + regression) | 1.06 s | 0.46-0.51 s |
| price, 200 000 paths | 0.753 s | 0.290 s path by path, 0.247-0.256 s batched |
| request (fit + price) | 1.82 s | 0.72 s |
| tape risks, 100 000 paths | 0.415 s | 0.233 s |

What is left of the fit is the regression (about 0.27 s here: a pivoted QR
per date on up to 50 000 rows) and it is still one thread, as the pilot is.

**Left.** Step 3 of #282: an `Exercise` operation in the IR reading the rule
as data, the price kernel on the GPU, then the risks (the decision held
fixed, as on the tape). The pilot on a pool.

## 16. Early exercise on the GPU, and the exercise regression's rank (#282 step 3, 2026-11-17)

**In the IR.** A script with `exercise()` / `call()` is lowered once its
rule is fitted (`ScriptedProduct::set_exercise_policy`, then
`ir::lower_script(..., ExerciseLowering)`). The decision is written with
the IR's own operations, `exercise_decide`'s in its order: the box as
`(r < lo) or (r > hi)` (no box is (-inf, inf), the same decision for every
regressor), `z = (r - mean) / scale`, the gain `0 + beta_t * phi_t` with
`phi_t` the product of the z's, then `not exercised and not outside and
gain > 0` (`< 0` for the issuer). The rule's numbers are each event's
terms, after the script's own, so the code depends only on the rule's
shape -- the regressors, the monomials (one degree for every date), holder
or issuer -- and the dates of a schedule keep sharing one block: one kernel
per product shape, cached as the others. Whether the right was exercised is
one more variable (index `n_vars`), which the existing passes carry like any
other. In a fuzzy `if` the interpreters do not blend it (a branch that ran
and exercised leaves it set); the IR writes that as the two flags' blend
read as a condition, `FuzzyPhi(then, else) != 0`, exact because the flag only
goes from 0 to 1 and one event decides once.

A comparison has no derivative, so the tangent and the adjoint hold the
decision fixed, as the tape does, with nothing new in the transformations.

What the IR does not follow stays on the CPU, the reason kept
(`ScriptedProduct::ir_refusal`) and shown in the diagnostics: two
`exercise()` in one event (the interpreters check one decision per date as
the path runs; the IR refuses it statically, also when the two sit in
exclusive branches), more than 8 regressors, a rule whose dates have
different monomials. The interpreted GPU kernels have no rule: with
`QM_SCRIPT_JIT=0` the GPU refuses these scripts and `auto` prices them on
the CPU.

**The rule decided by rounding: fixed.** Comparing the GPU with the CPU
found the first script that disagreed beyond the tolerance -- a Bermudan put
on `(max(K - S, 0), S)` -- and the reason was not the GPU. On in-the-money
paths the two regressors are collinear, and the fitted coefficients were
`1e13`-`1e14` and cancelling: a move of the spot by 4e-16 relative flipped
67 236 decisions on a 1e-4 grid of S. Issue #228's fix had set the QR's
threshold to 1e-10, but Eigen's `ColPivHouseholderQR::solve()` keeps every
pivot above machine epsilon (`nonzeroPivots()`); the prescribed threshold
only reaches `rank()`. The solve is now truncated at `rank()`: R's leading
block, the other coefficients 0. Where the basis has full rank at 1e-10 the
operations are the same, hence the same bits; only bases dependent to within
1e-10 move, and there the dropped coefficients were noise. After the fix the
rule above has no coefficient above 15, no decision flips, and the put on
`(payoff, spot)` prices as the put on `spot` alone (the payoff is a function
of the spot) -- which it should.

Displayed prices of early-exercise scripts move (200 000 paths against a
CRR tree of 60 steps per exercise period):

| Bermudan put | before | after | tree |
|---|---|---|---|
| 36/40, r 6 %, vol 20 %, 26 fortnights, (payoff, spot) | 4.46834 ± 0.00134 | 4.46875 ± 0.00175 | 4.46888 |
| 44/40, vol 40 %, 12 months, (payoff, spot) | 3.90000 ± 0.00187 | 3.90036 ± 0.00235 | 3.90271 |
| 40/40, vol 20 %, 12 months, (payoff, spot) | 2.28544 ± 0.00088 | 2.28543 ± 0.00099 | 2.28614 |
| 36/40, 26 fortnights, (spot) | 4.46875 ± 0.00175 | unchanged | 4.46888 |

The same regression fits the xVA's future values and the dynamic initial
margin (`PolynomialRegression`): it moves there only where a basis was
dependent to within 1e-10.

**Checked.** The IR's path against the bytecode's under the same rule (the
rule in `mc::ScriptPathView`), bit for bit, on six scripts -- two
regressors, none, a chooser, an issuer's call nested in an if, a negated
decision, an exercise inside an if on the spot whose fuzzy degree runs both
branches -- hard and fuzzy, numbers as constants and as terms, under
Black-Scholes, local vol and Heston, and the risks' variant against the dual
path (`ScriptIrExercise`); two rules of one shape give the same blocks; the
refusals. On the GPU (`GpuRisksTest.EarlyExercise*`): prices equal to the
CPU's on the same Philox paths (1e-9), risks to the tape's (1e-8), under
Black-Scholes (tangent), local vol (adjoint) and Heston, hard and fuzzy;
with compilation off the GPU refuses and `auto` says why.

**Measured** through `price_script` (one V100 against the CPU on two
threads, as in production; a monthly Bermudan put, 200 000 Sobol points,
the same prices and deltas on both):

| | CPU (2 threads) | GPU |
|---|---|---|
| Black-Scholes, price | 0.58 s | 0.48 s |
| Black-Scholes, price + AAD risks | 0.80 s | 0.44 s |
| local vol 252 steps/yr, price | 5.87 s | 1.98 s |
| local vol 252 steps/yr, price + AAD risks (38) | 44.6 s | 1.96 s |

The local-vol risks were over the API's 20 s. What the GPU requests spend
now is mostly the pilot: 50 000 paths simulated and run on one CPU thread.

**Left.** The pilot (and the regression) on a pool or on the device: §17.

## 17. The LSM pilot on the request's threads (2026-11-17)

With the pricing on the GPU (§16), the exercise rule's fit became most of a
request, and it ran on one thread. Measured on one core (a monthly Bermudan
put, 50 000 pilot paths): under Black-Scholes the draws and steps take
0.03 s, the script's runs 0.17 s, the regression stage 0.2 s; under local
vol at 252 steps a year the draws and steps take 1.7 s of a 2.0 s fit.

**The pilot's paths on a pool.** `fit_exercise_policy(..., pool)`: chunks of
paths, each worker with its own model clone, scenario, Philox source and
pilot state (`ScriptedProduct::make_pilot_state`: the machine's buffers and
scratch, or its own copy of the tree evaluator); path p keeps its draws (the
seed's complement, at path p) and writes slot p, so the rule is the same
bits on any number of threads (`Lsm.ThePilotOnAPoolFitsTheSameRule`:
compiled and tree, hard and fuzzy, a pilot of 10 007 paths in unequal
chunks). The binding gives it the request's threads, for prices and risks.

**The regression stage without copies.** The QRs themselves cost 0.06 s
for 12 dates of 25 000 rows; the rest was copying every member's regressors
into vectors of vectors, twice a date. The rows are now read where the pilot
left them and the fitted ones packed once, row-major
(`fit_exercise_regression(const double *rows, m, n, ...)`, the same
standardisation and operations in the same order), and the monomials are
evaluated without allocating: the rule's bits do not move.

Fit of the monthly Bermudan put (best of three; the rule identical to the
bit on every line):

| threads | Black-Scholes | local vol 252 steps/yr |
|---|---|---|
| 1 (before) | 0.39 s | 1.73 s |
| 1 | 0.38 s | 1.73 s |
| 2 (production) | 0.30 s | 0.99 s |
| 4 | 0.25 s | 0.60 s |
| 16 | 0.18 s | 0.26 s |

What does not scale under Black-Scholes is the pilot's bookkeeping (a path
of 12 steps allocates its decisions' vectors) and the regression, now
0.12 s. Under local vol on two CPUs the rest is the steps themselves: the
next lever is to simulate the pilot's paths on the GPU and run only the
script's branches on the host (0.17 s).

## 18. The fixed cost of a GPU call (#330, 2026-11-19)

Every GPU pricing paid ~1.8 ms whatever its path count: on a one-date
digital at 1 024 paths, nvprof counted **21 µs of kernels** in a 1.8 ms
call. The rest was administration repeated on every request. Each step
below was measured on its own (`benchmarks/gpu_call_floor.py`: library
products priced through `pricing_service` on typed Black-Scholes inputs,
warm kernel cache, one V100 with nothing else loaded, best of 30), and
every price and delta of the bench is the same to the bit after each step.

1. **The device's name read once** (`device_name`): `cudaGetDeviceProperties`
   cost 127 µs a call, only to label the diagnostics.
2. **CUDA's stream-ordered pool** (`detail::device_alloc` / `device_free`,
   `cudaMallocAsync` on the legacy default stream): the ~30 `cudaMalloc` and
   `cudaFree` of a request (430 µs under nvprof) reuse what the previous
   request freed. The pool keeps at most `QM_GPU_POOL_RETAIN_MB` (256 MiB by
   default) of idle memory, since the assistant's LLM shares the cards; out of
   memory, it releases its idle memory and retries once.
3. **The CPU pool started on demand** (`ThreadPool::start_on_demand`): the
   binding started and joined 15 threads for every request, GPU ones
   included -- ~30 % of a warm call (py-spy). They now start when a CPU
   engine first asks for them (`num_threads()`, `spawn_task`), so an `auto`
   request that falls back to the CPU keeps its threads. `available_cpus()`
   reads the cgroup files once.
4. **One copy for the request's arrays** (`DeviceArrays::put` / `flush`):
   the ~26 arrays are packed, 256-byte aligned, into one pooled chunk and
   copied once; the three functions that call `put()` flush before their own
   launches and before returning.
5. **No free-memory query for a small request** (`detail::launch_budget`):
   below 64 MiB in all, half of the free memory could only cap a launch on a
   card already nearly full; the two `cudaMemGetInfo` cost 44 µs.

Best of 30 (of 5 at 1 M paths), milliseconds:

| case | paths | before | 1 | 2 | 3 | 4 | 5 |
|---|---|---|---|---|---|---|---|
| digital call | 1 024 | 1.84 | 1.87 | 1.31 | 0.62 | 0.49 | **0.44** |
| digital call | 1 M | 2.38 | 2.48 | 1.52 | 0.78 | 0.64 | **0.59** |
| digital call, AAD greeks | 1 024 | 3.19 | 3.00 | 2.10 | 1.38 | 1.11 | **1.01** |
| digital call, AAD greeks | 1 M | 5.53 | 5.20 | 4.24 | 3.01 | 2.61 | **2.56** |
| phoenix autocall | 1 024 | 2.66 | 2.55 | 2.09 | 1.26 | 1.13 | **1.09** |
| phoenix autocall | 1 M | 3.30 | 3.29 | 2.78 | 1.69 | 1.50 | **1.48** |
| phoenix autocall, AAD greeks | 1 M | 8.95 | 8.75 | 7.39 | 6.62 | 6.19 | **6.20** |

What is left of the digital's 0.44 ms: ~0.19 ms of Python around the engine
(the template's render, pydantic, `start_on`, tracing spans), ~0.15 ms of
CUDA calls (four copies, four launches, six pooled allocations), and the
host's preparation of the request, with no single hotspot left. The
kernels themselves run 21 µs.

## 19. The errors of the page's defaults (#331 step 1, 2026-11-19)

Lot B must not optimise time per path at a fixed path count: the metric is
the time to reach an error target, discretisation bias included. Before
choosing targets, this step measures where the page's defaults stand.

`benchmarks/page_errors.py` sends every product of the library the request
the Price page sends with its default inputs (`model=auto`, SPY, or AAPL,
MSFT, GOOGL, AMZN for several underlyings, SAP.DE for a quanto; 4 % rate;
50 000 paths, 20 000 with several underlyings; seed 1; AAD greeks; device
`auto` with Philox), through `pricing_service` on the 2026-11-18 snapshot.
AAD greeks return no bias, so a second, price-only run gives it (halved
steps, or the multilevel run's bias test). Raw results, with every scalar AAD
sensitivity and each grid's nodes summed: `benchmarks/results/2026-11-19-page-errors.json`.

Columns: SE and bias as a share of the price. "delta / rho / div SE" are the
relative standard errors of the AAD sensitivities to spot, rate and
dividend; with several underlyings, the worst asset's (a minor asset's small
delta is relatively noisy by nature). Hull-White products: rho is the
parallel curve shift. "–" for the bias: not estimated (early exercise,
several assets, Hull-White).

| product | model | device | paths | price | SE % | bias % | bias / SE | delta SE % | rho SE % | div SE % |
|---|---|---|---|---|---|---|---|---|---|---|
| accumulator | slv | gpu | 50,000 | 671.2 | 0.52 | 0.21 | 0.4 | 11.2 | 8.4 | 8.9 |
| altiplano | local_vol | cpu | 20,000 | 1055 | 0.03 | – | – | 28.5 | 2.7 | 27.3 |
| american-call | slv | gpu | 50,000 | 57.55 | 0.41 | – | – | 27.5 | 5.3 | 4.8 |
| american-put | slv | gpu | 50,000 | 34.52 | 0.36 | – | – | 1.3 | 0.7 | 0.7 |
| asian-call | slv | gpu | 50,000 | 35.65 | 0.22 | 0.56 | **2.5** | 4.7 | 1.1 | 0.9 |
| asian-in-call | slv | gpu | 50,000 | 51.89 | 0.40 | 0.02 | 0.1 | 3.1 | 0.5 | 0.4 |
| athena-autocall | slv | gpu | 50,000 | 995.3 | 0.04 | 0.02 | 0.4 | 176.6 | 106.4 | 105.9 |
| atlas | local_vol | cpu | 20,000 | 95.01 | 0.28 | – | – | 76.4 | 5.6 | 16.0 |
| barrier-reverse-convertible | slv | gpu | 50,000 | 1032 | 0.02 | 0.00 | 0.1 | 18.1 | 1.7 | 17.8 |
| basket-call | local_vol | cpu | 20,000 | 94.18 | 0.42 | – | – | 98.4 | 6.9 | 19.7 |
| bermudan-swaption | hull_white | cpu | 50,000 | 2.712e+05 | 0.06 | – | – | – | 0.1 | – |
| best-of-call | local_vol | cpu | 20,000 | 274 | 0.40 | – | – | 106.4 | 16.0 | 46.6 |
| bonus-certificate | slv | gpu | 50,000 | 1103 | 0.04 | 0.03 | 0.6 | 10.9 | 1.4 | 4.3 |
| call-spread | slv | gpu | 50,000 | 53.81 | 0.23 | 0.01 | 0.1 | 0.5 | 0.4 | 0.3 |
| capital-protected-note | slv | gpu | 50,000 | 994.5 | 0.03 | 0.02 | 0.5 | 5.0 | 3.3 | 5.2 |
| chooser | slv | gpu | 50,000 | 81.06 | 0.32 | – | – | 2.1 | 0.9 | 0.7 |
| cliquet | slv | gpu | 50,000 | 63.21 | 0.09 | 0.43 | **4.6** | 1.1 | 0.2 | 0.2 |
| compound | slv | gpu | 50,000 | 28.63 | 0.68 | – | – | 1.6 | 0.6 | 0.5 |
| corridor-variance-swap | slv | gpu | 50,000 | -148.8 | 0.33 | 0.48 | **1.4** | 50.8 | 15.8 | 51.3 |
| digital-call | slv | gpu | 50,000 | 69.46 | 0.14 | 0.05 | 0.4 | 3.9 | 4.1 | 2.8 |
| digital-put | slv | gpu | 50,000 | 26.62 | 0.37 | 0.13 | 0.4 | 3.9 | 2.5 | 2.8 |
| discount-certificate | slv | gpu | 50,000 | 945.3 | 0.03 | 0.03 | **1.0** | 0.9 | 0.3 | 0.5 |
| dispersion-swap | local_vol | cpu | 20,000 | 384.3 | 0.10 | – | – | 4.5 | 1.4 | 5.9 |
| double-barrier-call | slv | gpu | 50,000 | 49.91 | 0.24 | 0.07 | 0.3 | 2.4 | 2.8 | 2.5 |
| double-no-touch | slv | gpu | 50,000 | 73.92 | 0.14 | 0.19 | **1.4** | 31.7 | 8.4 | 16.3 |
| down-and-in-put | slv | gpu | 50,000 | 25.11 | 0.75 | 0.47 | 0.6 | 4.4 | 3.1 | 4.0 |
| equity-forward | slv | gpu | 50,000 | 23.08 | 1.21 | 0.02 | 0.0 | 2.7 | 0.3 | 0.3 |
| european-call | slv | gpu | 50,000 | 57.59 | 0.38 | 0.30 | 0.8 | 3.8 | 0.6 | 0.5 |
| european-put | slv | gpu | 50,000 | 34.51 | 0.51 | 0.51 | **1.0** | 1.4 | 0.5 | 0.6 |
| european-swaption | hull_white | cpu | 50,000 | 1.881e+05 | 0.02 | – | – | – | 0.0 | – |
| everest | local_vol | cpu | 20,000 | 977.8 | 0.02 | – | – | 89.0 | 1.3 | 16.8 |
| fixed-lookback-call | slv | gpu | 50,000 | 74.51 | 0.25 | 0.03 | 0.1 | 10.5 | 0.5 | 0.5 |
| fixed-rate-bond | hull_white | cpu | 50,000 | 95.87 | 0.00 | – | – | – | 0.0 | – |
| floating-lookback-call | slv | gpu | 50,000 | 107.7 | 0.15 | 0.14 | 0.9 | 33.1 | 1.0 | 0.8 |
| forward-start-call | slv | gpu | 50,000 | 48.62 | 0.19 | 0.22 | **1.2** | 2.9 | 0.7 | 0.7 |
| globally-floored-cliquet | slv | gpu | 50,000 | 63.58 | 0.15 | 0.91 | **6.2** | 10.6 | 1.0 | 0.9 |
| himalaya | local_vol | cpu | 20,000 | 120.8 | 0.45 | – | – | 56.5 | 9.6 | 17.5 |
| interest-rate-swap | hull_white | cpu | 50,000 | 1850 | 3.21 | – | – | – | 0.0 | – |
| ladder-call | slv | gpu | 50,000 | 63.25 | 0.23 | 0.05 | 0.2 | 5.1 | 2.5 | 2.3 |
| napoleon | slv | gpu | 50,000 | 976.8 | 0.01 | 0.01 | **1.5** | 18.6 | 0.4 | 10.2 |
| one-touch | slv | gpu | 50,000 | 18.52 | 0.53 | 0.78 | **1.5** | 8.5 | 6.9 | 9.6 |
| outperformance-option | local_vol | cpu | 20,000 | 145.2 | 0.18 | – | – | 1.4 | 9.2 | 0.5 |
| phoenix-autocall | slv | gpu | 50,000 | 1020 | 0.04 | 0.04 | **1.0** | 50.6 | 7.8 | 132.5 |
| quanto-call | – | – | – | **fails**: MarketDataUnavailable | | | | | | |
| rainbow-call | local_vol | cpu | 20,000 | 138.1 | 0.44 | – | – | 252.5 | 8.7 | 24.6 |
| range-accrual | slv | gpu | 50,000 | 1014 | 0.01 | 0.01 | **2.2** | 10.0 | 0.2 | 1.5 |
| reverse-cliquet | slv | gpu | 50,000 | 1220 | 0.02 | 0.01 | 0.3 | 15.9 | 0.5 | 1.7 |
| reverse-convertible | slv | gpu | 50,000 | 1010 | 0.02 | 0.02 | **1.0** | 1.4 | 0.2 | 0.6 |
| shark-fin | slv | gpu | 50,000 | 1029 | 0.02 | 0.00 | 0.0 | 3.8 | 3.5 | 2.8 |
| twin-win | slv | gpu | 50,000 | 1018 | 0.04 | 0.04 | 0.9 | 7.8 | 3.4 | 1.4 |
| up-and-out-call | slv | gpu | 50,000 | 51.56 | 0.25 | 0.11 | 0.4 | 2.6 | 3.0 | 2.6 |
| variance-swap | slv | gpu | 50,000 | 23.65 | 5.10 | 6.72 | **1.3** | 154.6 | 50.9 | 64.3 |
| volatility-swap | slv | gpu | 50,000 | -3342 | 0.55 | 1.54 | **2.8** | 152.1 | 255.6 | 32.6 |
| worst-of-autocall | local_vol | cpu | 20,000 | 902 | 0.14 | – | – | 3.7 | 0.8 | 3.0 |
| worst-of-call | local_vol | cpu | 20,000 | 22.53 | 0.62 | – | – | 8.3 | 2.4 | 7.4 |
| worst-of-reverse-convertible | local_vol | cpu | 20,000 | 930.5 | 0.05 | – | – | 2.7 | 0.3 | 1.9 |
| zero-coupon-bond | hull_white | cpu | 50,000 | 78.32 | 0.00 | – | – | – | 0.0 | – |

### What it says

1. **`auto` means SLV on the GPU for every single-asset product** (its
   state carried across dates or not), local vol on the CPU for several
   assets, Hull-White for rates. Throughput work on single-asset products is
   therefore SLV work (#317's QE scheme).
2. **The price is precise; its bias often is not.** The standard error is
   below 0.5 % of the price on 49 of 56 products. But on **13 products the
   bias is at least the standard error** (bias / SE ≥ 1, in bold): the
   cliquets (4.6 and 6.2×), the Asian call (2.5×), the variance, volatility
   and corridor swaps, the touches, the forward-start call, the European put.
   On these, more paths buy nothing: the floor is the time step (stopping
   rule 3 of #331). Even the SLV European call carries 0.30 % of bias at the
   default 252 steps a year.
3. **The greeks are the binding constraint.** At the paths where the price is
   at 0.02-0.5 %, deltas are at 10-50 % on barriers, touches, lookbacks and
   the corridor swap, and pure noise on the Athena autocall (177 %), the
   variance and volatility swaps (150 %) and several multi-asset products.
   A precision target on the price alone would leave them as they are: they
   need their own tolerance (#331 step 2).
4. **Under SLV the page has no aggregate vega.** The adjoint gives one
   sensitivity per leverage-grid node (12 703 for SPY), each mostly noise,
   and no parallel vega with its standard error. The market-inferred target
   (ε ≈ k × |vega| × δσ) needs one: an AAD sensitivity to a single scale of
   the vol surface, so its standard error comes from the same paths.
5. **One default fails:** the quanto call's SAP.DE has no row in
   `prices.dividend_yields` (data-ingest).
6. Rates products are exact to the curve (bonds' SE 0) except the swap
   (3.2 %): its Monte-Carlo noise is all on a near-zero value, which a
   control variate on the closed-form swap would remove.

## 20. Andersen's QE for the price runs of Heston and SLV (#317, 2026-11-19)

§19 showed `auto` prices every single-asset product under SLV, and that on
13 products the discretisation bias was at least the standard error. SPY's
calibrated Heston breaks Feller badly (2κθ/ξ² = 0.13): the variance sits near
0, where full-truncation Euler is most biased.

**What changed.**
- `mc::qe_step` (`models/equity/path_steps.hpp`, host and device): Andersen's
  QE-M step (JCF 11(3), 2008), martingale-corrected, for Heston (L = 1) and
  SLV (L, the leverage at the step's start, scaling ρ and the drift: outside
  Andersen's derivation). Draw 0 sets the variance, draw 1 the spot's
  independent part. Written in the IR's operations and order so that the
  CPU models, the interpreted kernel and the kernel compiled from the IR
  (`ir_path.cpp`, `PathLayout::qe`) give the same numbers on the same draws.
- **Price runs only.** `simulate_script` steps by QE when the model asks
  (`ScriptModelSpec::variance_scheme`, `price_script(variance_scheme=)`,
  Euler by default in C++). Every risk route (`describe_for_risks`: duals,
  IR adjoint, Vibrato, second order) and multilevel (`at_refinement`) step by
  Euler: QE's branch switch and its atom at 0 have no pathwise derivative,
  and its inversion does not couple on summed increments.
- **The API** (`pricing_service._qe_price_euler_risks`): Heston and SLV
  price by QE; with AAD greeks, a QE price run and an Euler adjoint run,
  merged, the diagnostics naming both (and the adjoint run's own price).
  The kernel warm-up compiles the QE price kernels.
- **A fix in the old engine** (`engines/mc/heston_qe.cpp`): the exponential
  branch's moment generating function lacked the atom's probability p, so
  its correction blew the forward up once Feller fails; its tests all
  satisfied Feller.

**Bias against COS** (`benchmarks/heston_qe_bias.cpp`, 1y options, 4M
paths, 16 CPU threads), SPY's fit (Feller 0.13):

| steps/yr | Euler call / put | QE call / put | ms Euler / QE |
|---|---|---|---|
| 16 | +6.74 % / +13.6 % | +0.10 % / −0.29 % | 467 / 800 |
| 32 | +3.20 % / +6.15 % | +0.01 % / −0.03 % | 888 / 1 376 |
| 64 | +1.43 % / +3.11 % | +0.06 % / +0.09 % | 1 557 / 2 516 |
| 252 | +0.32 % / +0.86 % | +0.15 % / −0.17 % | 5 232 / 9 240 |

(noise: 0.05 % call, 0.16 % put). A QE step costs 1.7× an Euler step on
the CPU. **Time to a 0.1 % bias**: call, Euler ~800 steps (~17 s) against QE
32 (1.4 s), ~12×; put, Euler ~2 200 steps (~46 s, extrapolated at 1/n)
against QE 32, ~33×. At Feller 1.5, 0.5 and 0.18 the same picture (the
bench prints all four).

**On the page's products** (SLV, SPY, 50 000 paths, warm kernels): the price
moves where Euler was biased (the globally floored cliquet +0.75 %, 11.8
standard errors; the volatility swap 3.5 %); the price-only run costs +4 %
(median), the page with AAD greeks +11 % (the extra QE run), American
options +60 % (their exercise rule is fitted again for the price run).
Over 400 000 paths, against 504 steps a year, QE is within its noise at 64
steps a year on every product scanned (vanillas, Asian, cliquet, touches,
autocall, volatility swap) and drifts on the cliquet below that (−0.34 % at
32, the leverage frozen over a long step); Euler at 64 is 1 to 9 % off.

**The steps, lowered where it holds (2026-11-19, evening).** The scan above
ran on the 2026-11-18 snapshot. On the 2026-11-19 one (a new SLV fit, its
leverage on 129 time columns dense at the short end), a 1y put under SLV at
64 steps a year was 2 % above 504 a year, at 128 0.65 %, at 252 within its
noise: QE removed the variance's bias, not the one from holding the
leverage over a step. So:
- **Heston: 64 steps a year**, at least 32 over the product's life
  (`pricing_service._steps_per_year`). Against 504 a year, 400 000 paths:
  within 0.15 % on vanillas, Asian and digital from 0.25y up; at 0.1y the
  digital put was 0.75 % off with 6 steps, hence the floor.
- **SLV and local vol: 252**, unchanged. Since `auto` picks SLV for every
  single-asset product, the page's step count does not move; stepping SLV on
  its leverage's own time nodes would be the way to lower it.

**The greeks' own steps under Heston (issue #888, 2026-12-27).** The 64 steps a
year above were chosen for QE, and the Euler run behind the greeks took them
too. On SPY's fit of 2026-12-04 (2κθ/ξ² = 0.18) the library's capped cliquet
then had a delta 5.7 % low and a risk to θ of the wrong sign. Now, when the
request sets no step:
- the adjoint run takes 504 steps a year (`HESTON_ADJOINT_STEPS_PER_YEAR`);
- below Feller, the bumped prices behind the risks to v0, κ, θ, ξ, ρ step by QE
  at twice the price's steps (`HESTON_BUMP_REFINEMENT`);
- an early exercise keeps the rule of the price run, fitted at the price's steps.

A response warns (`heston_greeks_time_step`) when the Euler run's price is away
from the price shown by more than 3 standard errors and 1 %.

Capped cliquet, per 1,000 of notional, 65,536 paths; exact values from the
Heston validation file, deviation between seeds in brackets (4 seeds):

| Risk | Exact | Before | Now |
|---|---:|---:|---:|
| spot + 100 % | 161.3 | 152.1 (0.7) | 161.1 (1.2) |
| v0 | −3.3 | −4.6 (4.1) | −3.2 (1.8) |
| κ | −0.547 | +0.025 (0.065) | −0.577 (0.037) |
| θ | −25.9 | +19.8 (4.7) | −28.2 (2.4) |
| ξ | 4.08 | 1.24 (0.11) | 4.23 (0.06) |
| ρ | −31.4 | −29.6 (0.3) | −31.7 (0.1) |

What the steps change, same cliquet (2 or 3 seeds):

| Adjoint steps a year | delta | | QE bump steps a year | ξ | θ |
|---:|---:|---|---:|---:|---:|
| 64 | 152.3 | | 32 | 5.94 | −51.5 |
| 128 | 158.1 | | 64 | 4.44 | −30.4 |
| 252 | 159.9 | | 128 | 4.26 | −29.0 |
| 504 | 161.6 | | 252 | 4.15 | −25.5 |

**SLV's variance risks (issue #908, 2026-12-27).** #888 left SLV's bumps to
Euler, at 504 steps a year, for want of a reference. `qm_slv_variance_risks_bench`
gives one: a finite-difference solver in (S, v) written apart from the
library's, the leverage held as the paths hold it. With a leverage of 1 it gives
Heston's exact risks back (θ −25.6 for −25.9, ξ 4.07 for 4.08, ρ −31.46 for
−31.44). SPY's market of 2026-12-04, per 1,000 of notional, 65,536 paths; the
library bumps by 10 % (0.1 for ρ), so the reference is given at that bump, then
at 2 % (1 % for ρ). Mean of the seeds, its error in brackets, then one run's
reported error.

Capped cliquet, 32 seeds:

| Risk | Reference, 10 % | 2 % | Euler bumps | one run | QE bumps | one run |
|---|---:|---:|---:|---:|---:|---:|
| v0 | −2.16 | −2.18 | −1.58 (0.56) | 3.2 | −1.91 (0.21) | 1.1 |
| κ | −0.526 | −0.537 | −0.502 (0.008) | 0.050 | −0.522 (0.006) | 0.027 |
| θ | −25.2 | −26.2 | −24.2 (0.7) | 4.5 | −24.8 (0.5) | 2.5 |
| ξ | 4.135 | 4.114 | 4.048 (0.024) | 0.17 | 4.122 (0.024) | 0.13 |
| ρ | −31.47 | −31.13 | −31.31 (0.06) | 0.31 | −31.46 (0.03) | 0.21 |

Athena autocall, 3 years, smoothed as the greeks run is, 15 seeds (here the mean's
error is one run's reported error over √15):

| Risk | Reference, 10 % | 2 % | Euler bumps | one run | QE bumps | one run |
|---|---:|---:|---:|---:|---:|---:|
| v0 | −147.9 | −147.9 | −146.9 (4.7) | 18 | −149.9 (2.0) | 7.8 |
| κ | −3.29 | −3.27 | −3.33 (0.07) | 0.28 | −3.32 (0.04) | 0.17 |
| θ | −803.8 | −803.7 | −800.7 (6.2) | 24 | −810.8 (4.1) | 16 |
| ξ | 10.46 | 10.46 | 10.05 (0.24) | 0.93 | 10.61 (0.19) | 0.72 |
| ρ | −10.39 | −10.37 | −11.23 (0.52) | 2.0 | −10.64 (0.34) | 1.3 |

On the cliquet Euler's bias is real (3 to 4 errors on κ and ξ) and small: 2 to
5 % of the risk, at most two thirds of the error one run shows. On the autocall
it is within the noise. So the bias feared from the Heston figures of #888 is
not there. QE's is not resolved on either product, and its errors are lower by
a quarter to two thirds for the same ten pricings: the bumps take QE
(`_risk_run_steps`). On the card a page request (price and greeks) takes 13 to
16 % longer, the price and the delta being the same (V100s, median of 5,
`benchmarks/slv_bump_scheme.py`, shared server):

| Page request | Euler bumps | QE bumps |
|---|---:|---:|
| Capped cliquet | 0.94 s | 1.07 s |
| Athena autocall | 1.17 s | 1.36 s |
| One-touch | 0.99 s | 1.14 s |
| Phoenix autocall | 1.04 s | 1.17 s |

The delta and the leverage's risks still come from the
Euler adjoint. What remains is the bump's width: on the cliquet 10 % moves θ by
4 % and ρ by 1 %, under half of one run's error for θ and 1.6 of them for ρ.

**The bias shown, with its error.** The `discretisation_bias` from halving
the steps is |fine − coarse| from one seed: across 8 seeds its standard
deviation is 0.1–0.3 % of the price, under Euler as under QE, about as large
as the values shown. It now carries `discretisation_bias_std_error`: the
spread of the two runs' replicate-wise differences, the Sobol replicates
being shared (common random numbers), or the two errors combined without
replicates (an upper bound). The page shows a bias below twice its error as
"not resolved, below ≈ 2σ", a bound rather than a number the estimate
cannot back. The multilevel route's bias test carries its error since §28.

**Not done here.** At 50 000 paths the page's time is mostly fixed costs
(the chain read until the load registry exists, #332).

## 21. Lot B: the page's products, priced to a precision, their kernels classified (#331, 2026-11-19)

**Pricing to a precision** (steps 2-3 of #331, `api/app/precision.py`). A
request may carry `precision` instead of a path count: an absolute target, a
share of the price, or one inferred from the market, k × |vega| × δσ. δσ is
the vanillas' half bid-ask spread in vol at the product's horizon, the
tighter of call and put per strike, median near the money (0.041 vol pt on
SPY's 2026-11-19 chain, its one-year expiry); the vega a 1 % scale of every
vol of the model either way on the same draws. A pilot (8 192 paths, its bias
estimated with its error, §20) gives the dispersion; two plain runs (8 192,
32 768 paths) the fixed and per-path cost. The run stops at the first of
bias_floor (a bias resolved beyond 3σ by the pilot or 2σ by the run, at
least target/√2), out_of_budget, target_reached, time_budget, and the
response names it with the paths the target needed. The page offers
"Accuracy: a number of paths / a precision".

Measured on SPY (SLV, the 2026-11-19 fit): a 0.1 % target is reached on the
phoenix autocall in 0.2 s; on the vanillas, the digital, the cliquet and the
variance swap the time-step bias at 252 steps a year (0.2-0.3 %) is the
floor of any finer target -- the leverage held over a step, the same under
Euler and QE (1y call, 2M paths: 252 → 504 steps moves it by −0.19 under
Euler, −0.15 under QE). The market-inferred target (0.01-0.04 % of the price
on the vanillas) is beyond both the floor and the budget: the market quotes
SPY more precisely than 252 steps of this SLV price it.

**The kernels, classified** (ncu, one V100, the page's default requests):

| kernel | product | time | registers | occupancy | grid | bound |
|---|---|---|---|---|---|---|
| `qm_script_plain` | phoenix (SLV, 2y) | 17.4 ms | 97-100 | 25 % theor. | 256 blocks, 1.6 waves | latency (DRAM 23 %, SM 38 %) |
| `qm_script_adjoint` | phoenix (SLV) | 52 + 46 ms | 162 | 12.5 % | 31 blocks, then 1 | latency; 39 % of the SMs |
| `qm_script_plain` | European, local vol multilevel | 2-8 ms a level | 127 | | | |

Two changes, each measured alone, the same bits:
1. **One adjoint launch when it fits** (`draw_setup`): the 1 GiB scratch cap
   split SLV's adjoint (a gradient row of 12 908 parameters a thread, 34 MB
   a block) into 31 blocks and 1, and below one wave a launch takes as long
   whatever its block count. Now one launch when the whole request fits the
   budget and 4 GiB. Phoenix with AAD greeks: 314 → 273 ms.
2. **`qm_script_plain_r64`** for Heston and SLV: the price kernel at four
   blocks a multiprocessor (64 registers), one wave instead of 1.6. Kernel
   time −12 to −14 % under SLV (phoenix 17.4 → 15.7 ms, Athena 26.4 →
   23.1 ms), −9 % under Heston; local vol keeps the uncapped kernel, which
   spills at 64 registers (+44 %).

The page with AAD greeks, warm (median of 5): phoenix 314 → 249 ms, digital
188 → 169 ms, European call 145 → 128 ms, Asian 157 → 133 ms.

**What is left.** The adjoint's parallelism is the logical blocks' (32 blocks
of 256 threads, eight paths each in sequence) because a thread holds a dense
gradient row over the whole leverage grid; a path touches at most two nodes
a step. A sparse per-thread trail of (node, adjoint) folded in a fixed order
would let one thread take one path (65 536 threads), about 8× the adjoint's
parallelism -- its own lot (the IR's grid accumulation statements, the fold,
the CPU tape as oracle). Done in §22 (#342). And at 50 000 paths the page's fixed costs still
dominate until the chain cache's registry exists (#332).

## 22. The adjoint's sparse gradient trail: one thread a path (#342, 2026-11-20)

**The problem, measured** (§21): the GPU's per-path adjoint gave each thread a
dense gradient row over every parameter -- under SLV on the page's 100 × 129
leverage grid, 12 908 doubles, 100 KB a thread. That memory held the kernel
at eight paths a thread and 32 blocks of 256 threads (39 % of the SMs, 12.5 %
occupancy, latency-bound), and the rows were over 96 % zeros: a step reaches
two leverage nodes (SLV) or eight local-vol nodes. Setting them to zero
(`cudaMemset`, 846 MB a launch for the phoenix) and folding them cost more
than the kernel.

**The change.**

- **A sparse trail per path** (`GridTrail`, `src/gpu/script_jit_kernel.cu`):
  the backward sweep appends (parameter, adjoint) pairs in the order it
  produces them -- the grid's through `grid::grid_accumulate_to` /
  `leverage_accumulate_to` (`ir_grid.hpp`, the host's dense versions call
  the same functions), a grid parameter written as a block's output through
  `qm_theta_add`, and the scalar parameters' `lth` closing the trail.
  Pair e of thread t lives at `e × rows + t`: the warp's 32 paths write pair
  e in one coalesced store.
- **The trail's length bounded by construction**: `cuda_path_source`
  counts the adjoint's statements -- 8 pairs per `GridAccum`, 2 per
  `GridLevAccum`, 1 per grid output -- and a block has no loop, so a path
  writes at most `drawing steps × step + dates × event + init + n_risks`
  pairs. A longer trail would be a bug: the fold reports it, and nothing is
  written past the arrays.
- **One thread a path**, the price kernels' `logical_block_units` (lot P1g):
  65 536 threads where there were 8 192, the payoffs reduced by
  `logical_reduce_kernel` in the serial kernel's order (the price's bits are
  unchanged).
- **The fold, in a fixed order, no atomics** (`src/gpu/script.cu`):
  `fold_trails` gives each CUDA warp of the launch a dense row and reads its
  32 trails pair by pair (coalesced); lanes on the same parameter are summed
  in lane order -- 32 uniform shuffles, every lane summing those that share
  its parameter -- and the lowest adds the sum. `fold_batches` then sums the
  eight warps of each error batch (warp w of a logical block, units
  `32 w + lane + 256 k`) in the order k. A node's sum is taken in the order
  k, pair, lane: fixed by the units, whatever the launch size or the number
  of cards. The dense rows summed each thread's eight paths first: another
  order, within the CPU/GPU tolerance (2026-11-16).
- **The rows time-major**: at a given step the warp's paths reach the same
  time column, so the fold's rows keep the grid as `j × nK + i` (`GridOrder`)
  and the batches are written back in the risks' order.
- **The rows stay where the copy put them**: one host buffer per device,
  which `AdjointBlock` points into, instead of a vector per block. (Replaced
  in §23: the rows are folded as they arrive and not kept.)

**Each step alone** (phoenix autocall, 65 536 Philox paths, 504 daily steps
over two years, the page's 100 × 129 grid, one V100, ncu):

| Step | SLV | Local vol |
|---|---|---|
| Before: adjoint kernel (dense rows, 8 paths a thread) | 56.5 ms | 60.9 ms (European call) |
| Sparse trail, one thread a path: kernel | 17.2 ms | 47.2 ms, 5 launches of 7 blocks |
| Local vol: the per-thread pending-cell buffer removed | | 7.1 ms (98 registers, 173 before) |
| Fold, one warp a batch, divergent `__match_any_sync` groups | 16.4 ms | 40.6 ms |
| Fold, one warp per CUDA warp, then the batches | 27.0 ms | 15.5 ms |
| ... the rows time-major | 7.7 ms | 17.1 ms |
| ... 32 uniform shuffles in place of the groups | 5.0 ms | 7.0 ms |
| Rows into one host buffer: the call | 40.7 → 33.2 ms | |

Two dead ends, measured: the trail contiguous per path (`t × cap + e`) made
local vol's kernel 18.5 ms but SLV's 48.6 ms; the pending-cell buffer, which
summed a cell's eight nodes over consecutive steps against the dense rows'
read-modify-writes, desynchronised the lanes (each flushed when its own cell
changed, every store a sector of its own) and took 75 registers.

**Results.** Kernels (ncu): phoenix SLV 56.5 ms → 17.3 + 5.3 ms (adjoint +
fold), 107 registers, 256 blocks, 21.5 % achieved occupancy (register-bound
at two blocks a multiprocessor); digital SLV 34.8 → 10.1 + 3.4 ms; European
call under local vol 60.9 → 10.9 + 12.3 ms. The whole call
(`qm_gpu_risk_bench 65536`, median of 3):

| Script, model | Risks | Before | After |
|---|---|---|---|
| phoenix autocall, SLV page grid | 12 908 | 122.4 ms | 31.6 ms |
| digital call, SLV page grid | 12 908 | 101.0 ms | 23.7 ms |
| up-and-out call, SLV page grid | 12 908 | 108.8 ms | 30.1 ms |
| European call, local vol page grid | 12 903 | 125.4 ms | 31.4 ms |
| phoenix autocall, local vol page grid | 12 903 | 162.6 ms | 76.2 ms |
| European call, SLV 30 × 12 | 368 | 30.8 ms | 12.0 ms |
| up-and-out call, SLV 30 × 12 | 368 | 38.6 ms | 15.3 ms |
| European call, local vol 30 × 12 | 363 | 45.7 ms | 22.9 ms |
| phoenix autocall, local vol 30 × 12 | 363 | 77.5 ms | 66.3 ms |

The page with AAD greeks (the Price page's default request, SLV calibrated on
SPY, 50 000 paths, in process, warm, median of 5): phoenix 263 → 187 ms,
digital 183 → 127 ms, European call 139 → 79 ms, Asian 145 → 85 ms; the
prices are the same bits.

The risks against the CPU tape (`qm_gpu_risk_bench 65536`) are unchanged to
the digit: 1e-15 to 2e-13 relative on the page's grids. Two gaps predate this
lot and did not move: up-and-out call under SLV, 5e-9, and under Heston,
1.7e-10. New tests: the phoenix on the page's grid under local vol and SLV
against the tape at 1e-10 (`PageGridAdjointMatchesTheTape`), SLV's bits
whatever the launch size and card (`PageGridSlvAdjointIsBitReproducible`), and
SLV in `RisksAreTheSameBitsOnOneOrTwoCards`.

**What is left.** Local vol's trail is eight pairs a step, 49 KB a path for
the phoenix: within the 1 GiB scratch cap a launch then holds seven logical
blocks (0.7 of a wave), and the phoenix runs five launches (76 ms). A record
per step (four strikes, two dates, the weights) would halve it. The adjoint
itself is register-bound (98 to 107 registers, two blocks a multiprocessor).

## 23. The adjoint's host fold as the batches arrive (#348, 2026-11-23)

**Problem.** The GPU sums each batch's gradient (512 paths, or a launch's
share of a Sobol replicate) and copies one row of `np` doubles per batch to
the host. The host kept every row until the end of the run, then folded them
in one pass: host memory grew as paths × risks, ~385 B a path on the page's
grids (12,908 risks). At 5M adjoint paths under SLV that was 3.7 GB, which
the kernel OOM-killed in the 2 GB production container (#347).

**Change** (`simulate_script_adjoint`, `src/gpu/script.cu`):

- The `after` callback of each launch folds its rows into accumulators and
  drops them: the shifted sums `shift`, `s1`, `s1n`, `s2` (pseudo-random) or
  the replicate's sum (RQMC). One launch's rows go through a staging buffer
  of at most 64 MB (`kFoldStagingBytes`), the launch cut to fit.
- **Slices, so the bits do not depend on the cards** (ADR-G5,
  `RisksAreTheSameBitsOnOneOrTwoCards`). An accumulator per card would make
  the sums depend on where the cards split. The run is instead cut into at
  most 64 slices (`kFoldSlices`), of at least 16 logical blocks
  (`kFoldMinSliceBlocks`), never across a replicate. Their bounds depend on
  the path count alone, the cards share whole slices
  (`detail::run_on_n_devices`, as many cards as the blocks would use), and
  the slices merge in their order. Each slice's sums are re-centred on the
  first slice's shift: with y' = y + d, Σ n y' = Σ n y + d Σ n,
  Σ n² y' = Σ n² y + d Σ n², Σ n² y'² = Σ n² y² + 2 d Σ n² y + d² Σ n². This
  is exact algebra, rounded differently from the single chain.
- Host memory: at most 64 × 4 × np doubles (26 MB at 12,908 risks) plus the
  staging, whatever the path count.

**A dead end, measured.** With one slice per block group of any size, the
page's 65,536 paths (16 blocks, one card) got 16 slices whose sums are
zeroed: +2 to 3 ms (+3 to +9 %) against the single buffer. The minimum of 16
blocks a slice gives that run one slice, and the regression is gone.

**Numbers.** The risks agree with the previous fold to 2e-16 relative
(Philox) and to the bit (Sobol RQMC, one slice a replicate), errors
included. Against the CPU tape (`qm_gpu_risk_bench 65536`) they are unchanged:
2.3e-13 (phoenix, SLV page grid) and 3.0e-16 (local vol page grid).

`qm_gpu_risk_bench n gpu`, the old and new binaries alternated, median of 5
(65,536) or 3 runs, two V100s:

| Paths | Script, model | Before | After |
|---|---|---|---|
| 65,536 | phoenix autocall, SLV page grid | 38.9 ms | 37.6 ms |
| 65,536 | digital call, SLV page grid | 25.8 ms | 25.6 ms |
| 65,536 | phoenix autocall, local vol page grid | 80.6 ms | 78.8 ms |
| 1M | phoenix autocall, SLV page grid | 553.7 ms | 314.1 ms |
| 1M | digital call, SLV page grid | 483.8 ms | 252.6 ms |
| 1M | phoenix autocall, local vol page grid | 848.9 ms | 581.0 ms |
| 4M | phoenix autocall, SLV page grid | 2,060 ms | 1,170 ms |
| 4M | digital call, SLV page grid | 1,768 ms | 976 ms |
| 4M | phoenix autocall, local vol page grid | 3,144 ms | 2,357 ms |

The large runs gain because each card now folds its own batches while it
runs, where the host used to fold all of them in one pass at the end, after
writing and re-reading a buffer of several GB.

Peak RSS, phoenix SLV page grid (`qm_gpu_risk_bench`): 718 → 411 MB at 1M
paths, 1,873 → 411 MB at 4M. Through the API (Athena autocall on SPY, model
auto → SLV, 10,503 risks, Sobol RQMC, AAD greeks), with 478 MB for the same
pricing without greeks:

| Paths | Before | After |
|---|---|---|
| 500k | 614 MB | 459 MB |
| 2M | 1,106 MB | 466 MB |
| 5M | 1,764 MB | 466 MB |

New test: `GpuRisksTest.AdjointHostMemoryDoesNotGrowWithThePaths`, where
2M adjoint paths must stay within 64 MB of the peak RSS of 256k paths. It
fails on the previous fold (+706 MB).

**What is left.** Folding on the GPU and copying back only the accumulators
would remove the rows' device-to-host copy (GBs at millions of paths).
That would be a separate, measured change.


## 24. The adjoint's launches: one wave, not five under-filled ones (#350, 2026-11-23)

**The issue's lead did not hold.** #350 read the adjoint kernel as register-bound (98 to 107 registers, two blocks a multiprocessor) and proposed capping the registers. Measured with ncu on one V100, phoenix autocall on the page's grids, 65,536 Philox paths:

| Kernel | Registers | Occupancy (theoretical / achieved) | Kernel time |
|---|---|---|---|
| SLV, as built | 107 | 25 % / 21 % | 17.3 ms |
| SLV, `__launch_bounds__(256, 3)` | 80 | 37.5 % / 35 % | 20.3 ms |
| SLV, `__launch_bounds__(256, 4)` | 64 | 50 % / 38 % | 21.5 ms |
| Local vol, as built | 98 | 25 % / **12 %** | 7.1 ms a launch |
| Local vol, `(256, 4)` | 64 | 50 % / **12 %** | 8.1 ms a launch |

The kernel as built does not spill (no local-memory traffic). Capped at 64 registers it spills 9.8 GB of loads and 6.0 GB of stores, and the cycles per issued instruction go from 8.6 to 17.7. Its stalls are fixed-latency dependencies and the FP64 pipe (45 % active), not memory latency. More warps do not pay for the spills, so the cap was dropped.

**What did hold: the launch size.** Local vol's achieved occupancy stays at 12 % whatever the registers, because each launch had **56 blocks for 80 multiprocessors**. Its trails take 4.7 GB for the phoenix, above the 4 GiB a request could take in one launch, so it fell to the 1 GiB scratch cap: five launches of 7 logical blocks, each under one wave and each as long as a full one. Two changes, both needed:

1. One launch up to **8 GiB** (`kOneLaunchBytes`, `src/gpu/script.cu`), still within half the memory available.
2. The available memory counts the **pool's idle memory** (`pool_idle_bytes`, `src/gpu/logical_blocks.cuh`). `cudaMemGetInfo` does not see it as free until the pool trims at a synchronisation, so the request after a large one saw half the card and fell back to five launches.

Phoenix, local vol, page grid: five launches of 56 blocks (5 × 7.1 ms) → one of 256 blocks (18.8 ms).

**The pool must keep that memory.** With the default 256 MiB retained, the request after a large one pays for the release of the excess: the SLV phoenix that follows the local-vol one ran +17 %, and isolated it does not move. Trimming at the end of each request was measured worse, +12 to +169 % on every case, since every request then allocates its memory again. The pool now keeps up to `QM_GPU_POOL_RETAIN_MB` (production: 6144) while the API is busy, and `api/app/gpu_pool.py` gives it back down to 256 MiB after 30 s without a pricing (`gpu::trim_idle_pools`, which must synchronise the card first or releases nothing). On a local API, a local-vol adjoint pricing held 4,370 MiB after it ran; 10 s idle later the pools had released 3,808 MiB.

**Numbers.** `qm_gpu_risk_bench 65536 gpu`, median of 5, old and new binaries alternated, pool kept at 8 GiB:

| Case | Before | After |
|---|---|---|
| phoenix autocall, local vol 30 × 12 | 63.5 ms | 34.9 ms |
| up-and-out call, local vol 30 × 12 | 39.9 ms | 27.1 ms |
| variance swap, local vol 30 × 12 | 45.0 ms | 31.7 ms |
| phoenix autocall, local vol page grid | 76.1 ms | 45.8 ms |
| SLV, Heston, Black-Scholes cases | | within noise (isolated: the same to 0.1 ms) |

The risks are the same bits: only the launch size changed, and the result does not depend on it (`PageGridSlvAdjointIsBitReproducible`). The gaps to the CPU tape are unchanged (3.0e-16 local vol, 2.3e-13 SLV, page grids). New test: `GpuRisksTest.IdlePoolsGiveTheirMemoryBack`.

**What is left.** SLV's adjoint on the page (256 blocks for 160 resident: 1.6 waves) is bounded by its FP64 dependency chains, not by memory or registers. Shortening those chains in the generated adjoint is a change to the IR's code generator (WP 27), not to the launches.

## 25. The grid searches started from the path's last cell (#361, 2026-11-24)

**§24's reading, checked against the profile.** §24 left SLV's adjoint "bounded by its FP64 dependency chains", and #361 proposed shortening them in the generated code: shared subexpressions, divisions and `sqrt` replaced by inverses. The instruction-level profile does not support that lead (ncu `SourceCounters`, phoenix autocall, page grid, 65,536 Philox paths, one V100). The FP64 divisions and square roots (`MUFU.RCP64H`, `MUFU.RSQ64H` and their Newton steps) take about 1 % of the stall samples each. Where the samples are:

| Where | Stall samples |
|---|---|
| The draws, recomputed in the backward sweep: Φ⁻¹ (four calls a step, two factors × two sweeps) | 21 % |
| The draws: Philox | 12 % |
| **Four bisections a step** in the leverage grid (strike and time, forward and backward): 7 dependent loads each | **21 %** |
| The cells' set-up and the model's arithmetic | the rest |

So the dependency chains that cost the most were the grid searches: each iteration loads `x[mid]`, compares it, and only then knows the next address.

**The change.** `mc::lower_index_from(x, n, v, hint)` (`models/equity/path_steps.hpp`) starts the search from the path's previous answer. It walks one node at a time, at most four, and otherwise falls back to the bisection. A path's time moves by at most one node a step. Its spot moves by about one strike: the page's strikes are 1.2 % apart in log-moneyness, about a day's move. With the neighbours only (h, h ± 1), 92 % of the warps still had a lane that fell back to the bisection, and the warp waited for it: hence the walk. The answer is unique (the first i with `x[i] >= v`), so it is `lower_index`'s exactly, NaN included, and every result keeps its bits.

The hints, `mc::GridHint{k, t}`, live in the driver of each GPU kernel, one per path, and the frame points to them (`QmFrame::hint`). A first version held them in the frame itself. Writing through the generated code's `const QmFrame *__restrict__` made the compiler drop the grids' read-only loads (`LDG.E.64.CONSTANT` became `LDG.E.64`), and the kernel was 6 % slower. The CPU calls the same functions without a hint, unchanged.

**Numbers.** Kernel, ncu, phoenix autocall on the SLV page grid, 65,536 paths: 17.30 → 16.4 ms (−5 %). Instructions 2.406 → 2.261 billion; registers 107 → 110; the bisection loops are gone from the hot blocks. Whole call, `qm_gpu_risk_bench`, base and new binaries alternated five times, median, ms:

| Case | 65,536 paths | 1M paths |
|---|---|---|
| phoenix autocall, SLV page grid | 32.4 → 36.1 (within noise: runs spread over 31-38 on both binaries) | 554 → 545 |
| digital call, SLV page grid | 28.5 → 28.0 | 374 → 375 (within noise) |
| phoenix autocall, local-vol page grid | 51.5 → 50.8 | 1,071 → 1,043 (−2.6 %) |
| European call, local-vol page grid | 37.3 → 37.2 | |
| phoenix, local vol 30 × 12; phoenix, Heston | unchanged | |

Every case gives the same bits, compared on the risk vectors' 17 digits (`QM_RISK_DUMP`, new in `qm_gpu_risk_bench`). New tests: `GridSearch.*` (any hint gives `lower_index`'s answer; the hinted lookups keep their bits along a path).

**Where the call's time goes now** (ncu, 1M paths, per call of ~550 ms): the adjoint kernel takes 248 ms in 29 launches, `fold_trails` 78 ms, `fold_batches` 5 ms. The remaining ~220 ms is on the host, between the launches. Inside the kernel, the draws recomputed by the backward sweep are now the largest item (about a third of the samples). In order:

1. **The host's time between launches** (~40 % of the call at 1M paths): overlap the next launch with the previous one's copy and fold.
2. **The draws**: store the gaussians of the forward sweep in the checkpoint rows (2 doubles a step, coalesced: 8 KB a path on 504 steps), instead of recomputing Philox and Φ⁻¹ backwards. This is a memory-for-compute trade against `etc/bytecode-aad-gpu-ordre-2.md` II.4's choice ("the draws are not stored").
3. The FP64 arithmetic of the step itself, the lead of #361: small by the profile, last.

## 26. The multilevel corrections of discontinuous payoffs (#363, 2026-11-24)

Giles & Szpruch (*Multilevel Monte Carlo methods for applications in finance*, 2012, §3.2–3.5) improve the variance of the corrections, V_l = Var[P_l − P_{l−1}], with **estimators that differ on the fine and the coarse path**. The coarse path conditions on more information, borrowed from the fine path's Brownian increments. E[P^c_{l−1}] = E[P^f_{l−1}] still holds by the tower property, so the telescoping sum is unchanged:
- for a digital, the conditional expectation over the last step, with the coarse path conditioning also on the fine increment of the first half of its last step (their eq. 20);
- for a continuous barrier, the bridge survival per step, with the coarse step's midpoint sampled from the fine increments.

Our engine evaluates **the same estimator** on both paths (`LevelSampler::evaluate`), and each level computes `lastStep*` and the bridge survivals on its own steps.

**Measured** (`qm_mlmc_conditional_bench 200000 6`): local vol on `testMlmc`'s skewed 5 × 3 surface, log-Euler, PCG32, fixed levels 0..6 with 200,000 paths each. Level 0 takes monthly steps, or daily ones for the daily barrier (levels 0..4 there). β and α are least-squares slopes over levels 1..L. γ = 1.

| Product | Estimator | V_1 | V_6 (V_4 daily) | β | α |
|---|---|---|---|---|---|
| Vanilla call K = 100 | hard | 1.59 | 0.041 | **1.05** | 0.98 |
| | `lastStepCall`, each level on its own last step | 8.01 | 0.264 | 0.98 | 0.81 |
| Digital K = 100, pays 100 | hard | 249 | 43.5 | **0.51** | 1.04 |
| | `lastStepDigital`, each level on its own last step | 183 | 31.7 | **0.51** | 0.94 |
| Up-and-out call, B = 130, continuous | `survivalBelow` on each level's steps | 5.74 | 0.84 | **0.55** | 0.93 |
| Up-and-out call, B = 130, daily closes | hard (the library's script) | 2.37 | 0.79 | **0.53** | 1.07 |

What it says:
1. **The discontinuous payoffs are all at β ≈ 0.5**, as Giles finds for the Euler step: an O(h^{1/2}) share of the paths ends near the discontinuity. With β < γ = 1, a multilevel run costs O(ε^{−2−(γ−β)/α}) ≈ ε^{−2.5} instead of ε^{−2}.
2. **The conditional primitives, evaluated the same way on both levels, do not change the rate.** The digital's V_l falls by about 27 % at every level, with β unchanged. The vanilla on `lastStepCall` is **six times worse** than the hard payoff at every level. The fine path conditions at T − h, the coarse path at T − 2h, and the conditional expectation's own increment over [T − 2h, T − h] is O(h^{1/2}). That is the term the coarse variant removes. So the primitives serve plain Monte Carlo and the pathwise greeks (WP 27 §14.8), not multilevel as they stand.
3. **The continuous barrier's bridge on each level's own steps stays at β ≈ 0.55.** Giles's coarse midpoint is what lifts it.

### 26.1 The coarse path conditioned on the fine one (CPU, 2026-11-24)

**What changed.**
- `ISimulationModel::condition_on_fine_half_steps(half, share)`: for each step k of the coarse model, `half[k]` is the part of its normalised draw that the fine level's first sub-step carries, a = √(h₁/Δt) z₁, and `share[k]` = h₁/Δt is that sub-step's share of the step. The coarse draw is then z = a + √(1 − w) z′, with z′ independent.
- `mlmc_detail::LevelSampler` fills `half` before each coarse path, from the fine draws it already sums. That covers the CPU's two multilevel routes, MLMC and MLQMC (the default for scripts).
- `LocalVolSimModel` uses it whenever it is set. Given a, the log-Euler step's end is lognormal around log S + drift + σ√Δt a, with log-variance σ²Δt (1 − w), so:
  - `lastStep*` is Black's formula with forward S e^{drift + σ√Δt a + σ²Δt(1−w)/2} and log-variance σ²Δt(1 − w);
  - a bridge survival goes through the midpoint S_mid = S e^{drift·w + σ√Δt a}, the Brownian interpolant at the fine path's increment, as two bridges of log-variances σ²Δt·w and σ²Δt(1 − w).

  Both are conditional expectations of the estimator each level computes on its own steps, so every level keeps its mean (tower property). The Milstein step is not lognormal given part of its draw, so the model declines there.
- `MlmcSettings::coarse_conditioning` and `MlqmcSettings::coarse_conditioning` are on by default, and off only to measure (`simulate_mlmc_fixed(..., coarse_conditioning)`).
- **Not on the GPU yet.** The GPU multilevel run (§10) prices its fine and coarse grids as two separate kernel runs, so its coarse pass has no z₁. For a script that reads step quantities, the CPU and the GPU multilevel prices now differ within their noise.

**Measured** (the same bench and draws as above; cost = (Σ_l √(V_l C_l))², what an optimal multilevel run spends for a given ε, up to the factor ε⁻²):

| Product | Estimator | V_1 | V_6 | β | Cost |
|---|---|---|---|---|---|
| Vanilla call | hard | 1.59 | 0.041 | 1.05 | 8,014 |
| | `lastStepCall`, each level on its own steps | 8.01 | 0.264 | 0.98 | 22,902 |
| | `lastStepCall`, **coarse conditioned** | **1.39** | **0.040** | 1.02 | **7,412** |
| Digital, pays 100 | hard | 249 | 43.5 | 0.51 | 1,235,719 |
| | `lastStepDigital`, each level on its own steps | 183 | 31.7 | 0.51 | 913,061 |
| | `lastStepDigital`, **coarse conditioned** | **41.7** | **7.51** | 0.50 | **287,131** |
| Up-and-out, continuous | `survivalBelow`, each level on its own steps | 5.74 | 0.84 | 0.55 | 25,894 |
| | `survivalBelow`, **coarse conditioned** | **4.76** | **0.68** | 0.56 | **21,328** |

What it says:
1. **The vanilla on `lastStepCall`** is no longer worse than the hard payoff: its corrections are 6 times less noisy than before the change and 8 % cheaper than the hard payoff's.
2. **The digital's corrections are 4.4 times less noisy at every level.** A multilevel run costs 4.3 times less than with the hard payoff, and 3.2 times less than with the primitive alone.
3. **The rate does not move: β stays at 0.5.** Giles's h^{3/2} for the digital and the barrier needs a scheme of strong order 1 (Milstein). With log-Euler, the fine and coarse spots differ by O(h^{1/2}), and the conditioning removes a constant, not an order. Our Milstein is refused by the last step's closed form (its step is not lognormal) and made the coupling worse on market grids (§9.3). So the gain is a constant factor, the same at every ε.
4. **The barrier gains least (−18 %).** Its corrections are dominated by the endpoints' own O(h^{1/2}) gap, not by the midpoint the coarse path lacked.

Tests (`tests/testMlmc.cpp`):
- `CoarseConditioningLeavesHardPayoffsAlone`: the same bits, on or off, with no step quantity;
- `CoarseConditioningKeepsTheTelescopingSum`: the conditioned levels add up to plain Monte Carlo on the finest grid, for `lastStepCall`, `lastStepDigital` and the bridge;
- `CoarseConditioningShrinksTheCorrections`: V_l below 0.4 × the unconditioned one, on the same draws, with the same mean;
- `CoarseConditioningNeedsTheLognormalStep`: the Milstein step declines.

**Left (#363):**
- the library's digital on `lastStepDigital`: done in #365 (WP 27 §14.17); its barriers stay daily-monitored, which is what their term sheets say;
- the same conditioning in the GPU multilevel run: done, §26.2;
- the daily-monitored barrier, whose indicator at each date cannot be replaced by a conditional probability without bias (the path goes on from the simulated point). Giles's change of measure is the candidate there;
- a lognormal Milstein-like step, if the rate rather than a constant is wanted. Measure first.

### 26.2 The same on the GPU (2026-11-24)

**How.** The GPU's multilevel level runs its fine and coarse grids as two separate kernel runs (§10). With conditioning on (`MlqmcSettings::coarse_conditioning`, `PricingSettings::mc_mlmc_coarse_conditioning`), under local vol, for a script that reads step quantities, with compiled kernels:
- the coarse run reads the **fine** Sobol tables (`mc::coupled_sobol_tables`), so it follows the fine run's Brownian path;
- its model carries each step's share of the fine level's first sub-step (`DeviceModel::half_share`);
- the kernel's driver (`step_draws`, `src/gpu/script_jit_kernel.cu`) builds coarse step d from fine draws 2d and 2d + 1: z = √w z₁ + √(1 − w) z₂, and hands a = √w z₁ to the step as one more draw;
- the IR's local-vol step (`PathLayout::half`, one more step-row column for w) takes `last()` and the bridge survivals conditionally on a. These are §26.1's formulas in IR operations, so the price, tangent and adjoint kernels all have them (multilevel risks too, §10.2).

The interpreter cannot do it and refuses (`compiled_kernels`). A first version built the step rows on the host without the new column (`path_unit`, and the adjoint's layout in `script.cu`): the kernel read past the row, the coarse path left the fine one's Brownian path, and the adaptive run climbed to level 10 with a bias estimate of 20.5. The layout is now built the same way on both sides.

**Measured** (`qm_gpu_mlqmc_conditional_bench 4096 6 cpu`): fixed levels 0..6, 32 replicates × 4,096 Sobol points each, the skewed 5 × 3 local vol of §26. V_l is the variance of the level's mean over the replicates times its points; cost = (Σ √(V_l C_l))².

| Product | GPU, coarse on its own steps | GPU, coarse conditioned | CPU, coarse conditioned |
|---|---|---|---|
| Digital on `lastStepDigital` | 11,810 | **2,988** (÷4.0) | 3,523 |
| Vanilla on `lastStepCall` | 1,310 | **7.3** | 16.5 |
| Up-and-out on `survivalBelow` | 544 | **416** (−24 %) | 470 |

- The vanilla's 1,310 comes from levels 5 and 6 (V_5 = 0.65 against about 0.004 below): the unconditioned last step's O(h^{1/2}) term with Sobol's heavy replicates. On levels 1 to 4 the conditioning divides V_l by 1.7 to 5.7.
- The GPU's conditioned levels agree with the CPU's within 1.5 standard errors at every level. Above level 0 they are the same estimator on other draws (the GPU's fine bridge is nested on the coarse one), so they agree within errors, not to the bit.
- The GPU fixed run takes 0.1 to 0.6 s per product, the CPU's 24 to 39 s.

Test: `GpuMlqmcTest.TheConditionedCoarsePathIsTheCpusAndCheaper`, the digital and the up-and-out by the adaptive run: GPU conditioned against the CPU and against the GPU unconditioned, within error.

### 26.3 Lookbacks and Asians on fixed dates need nothing (2026-11-25)

Giles & Szpruch's lookback and Asian estimators (the bridge interpolant's minimum or integral, with the coarse path's midpoint) are for **continuous** monitoring. The library's are monitored on fixed dates: weekly or daily closes for the lookbacks, twelve monthly closes for the Asian. Both levels step through those dates, and the payoff, a maximum or an average of the closes, is a Lipschitz function of them. So their corrections should decay as the vanilla's do. Measured (`qm_mlmc_conditional_bench 200000 6`, the same skewed local vol, fixed levels 0..6, 0..4 for the weekly lookback):

| Product | V_1 | V_L | β |
|---|---|---|---|
| vanilla call (§26) | 1.59 | 0.041 | 1.05 |
| Asian call, 12 monthly fixings | 1.08 | 0.032 | **1.02** |
| fixed lookback call, weekly closes | 0.34 | 0.040 | **1.03** |
| up-and-out call, daily closes (§26) | 2.37 | 0.79 | **0.53** |

The fixed-date payoffs that stay at β ≈ 0.5 are those with an indicator at a date: daily-monitored barriers and autocall triggers.

### 26.4 Knock-outs on dates: the step conditioned on survival (#369, L1, 2026-11-25)

**Why this method.** The barriers on daily closes stay at β ≈ 0.5 (§26.3), and their pathwise delta is zero without fuzzy. Two methods remove the indicator. The comparison is written on #369:
- Glasserman & Staum (2001), conditioning on one-step survival: one Φ and one Φ⁻¹ a date, and no bias.
- Numerical smoothing (#374, lead 1): 10 to 20 path evaluations a path.

The maintainer chose Glasserman & Staum for the daily barriers and the autocall triggers (#370). Numerical smoothing stays for what it does not cover: multi-asset triggers, and Heston/SLV with Feller broken.

**The language.** `knockOutAbove(L)` / `knockOutBelow(L)` is a statement of its own on a date. The parser writes it as `#knockout = #knockout * w`, w a `NodeStepQuantity` of the new kind `StepQuantity::KnockOut`. A pass (`scripting/visitors/knock_outs.hpp`) then:
- starts the weight at 1;
- moves each date's knock-outs to the front of that date;
- multiplies every `pays` from the first knock-out's date on by the weight.

The evaluator, the bytecode and the tape need nothing new. The level must be known today, as the maintainer decided: a number, a term, or a fixing already taken (`barrier * s0`). It is folded once the historical fixings are replayed. Several knock-outs at one date make a corridor.

**The models** (`models/equity/knock_out.hpp`, `condition_on_survival`):
- The step into the date is lognormal given the path: ln S′ = ln S + m + s z. The model draws z from the normal truncated to the safe side, z′ = Φ⁻¹(Φ(dl) + u (Φ(du) − Φ(dl))), and writes p = Φ(du) − Φ(dl) into the slot.
- For the differentiated types, z′'s derivatives come from two Newton steps on Φ(z′) = c, starting from the double inverse: the value stays the double one, and the derivatives are exact to second order.
- A path whose p falls below 1e-14 is dead: its weight is under 1e-14, and beyond that 1/φ(z′) overflows.
- Black-Scholes and local vol (log-Euler) condition their step. On multilevel's coarse path conditioned on the fine one (§26.1), only the part of the step after the fine half-step a is conditioned, with the fine path's own last draw (the same uniform).
- Heston and SLV (L3, below) condition their spot draw. Rough Bergomi, Bates with jumps and Hull-White's equity refuse (`refuse_knock_outs`).
- The IR's paths compute it too (L4, below), so it runs on the GPU like the other step quantities.

**Measured** (`qm_mlmc_conditional_bench 200000 6`: the same skewed local vol, up-and-out call K = 100, B = 130 on daily closes, fixed levels 0..4):

| Estimator | Price | V_1 | V_4 | β |
|---|---|---|---|---|
| hard (`alive` flag) | 5.4495 ± 0.0183 | 2.37 | 0.79 | 0.53 |
| `knockOutAbove`, each level on its own steps | 5.4480 ± 0.0168 | 1.16 | 0.59 | 0.33 |
| `knockOutAbove`, coarse conditioned on the fine path | 5.4477 ± 0.0164 | **0.31** | **0.12** | 0.46 |

- The prices agree.
- The corrections are 6 to 8 times less noisy, but **β stays near 0.5**, not the β ≈ 1 #369 hoped for. The reason is Euler's strong order 1/2. The fine and coarse states before the step differ by O(√h), and the weight's slope, ∂p/∂S ~ 1/(σ√h_last), grows as the last sub-step shrinks with the level. So the gain is a constant factor: the multilevel cost (Σ √(V_l C_l))² over these levels falls from about 120,000 to 39,500 (÷3).
- Level 0's variance falls by 13 % (60.9 → 52.9).
- Lifting β needs a strong-order-1 step that stays lognormal: #371.

**Greeks.** The weight is smooth in the parameters, so the adjoint delta needs no fuzzy. Under Black-Scholes and local vol it is the bumped price's on common draws, to 2e-4 (the remaining difference is the call's kink crossed within ±h). Under Heston and SLV with Feller broken, it would have #372's defect: ∂p/∂S ~ φ / (S s), with s → 0. That is for L3.

**L3: Heston and SLV.** Given the variance, the spot's step is lognormal, so its draw is conditioned:
- *Euler* (prices and every adjoint): `z_spot` alone drives the spot, ln S′ = ln S + (r − q − ½ L² v⁺) dt + L √v⁺ √dt z_spot. The conditioned z_spot then drives the variance through ρ, as a T: `heston_variance_step` takes it, so the adjoint keeps dv′/dz′.
- *QE* (price runs, #317): the variance is drawn first (`qe_variance_step`, split out of `qe_step` with the same bits). The spot is lognormal in z_s, with mean (r − q) dt + K₀* + K₁ v + K₂ v′ and variance K₃ v + K₄ v′, and z_s is conditioned.
- Heston is the Bates model with no jumps; with jumps the step is a mixture, and it refuses.

Measured against the hard script on the same model (corridor up-and-out, monthly, Feller 0.42, skewed leverage for SLV): Euler and QE agree within error. Under stochastic vol the error barely moves, within the noise of 16 replicates. Feller holding (1.78), the Heston adjoint delta is the bumped price's to 2e-4. Below Feller, the weight's slope carries 1/(L √v √dt), as `lastStepDigital`'s (#372), so the greeks are withheld with `last_step_digital_greeks_withheld` (`ScriptAnalysis::knock_out`).

**Model choice.** A knock-out is analysed as the barrier on dates it replaces: path-dependent (`ScriptAnalysis::knock_out`), not a bridge survival. So `auto` gives it the hard script's model, SLV when the market allows a stochastic model, and the two writings agree on it (`test_auto_prices_a_knock_out_on_the_model_of_the_hard_barrier`). That was the condition for migrating the library (L2) without moving its prices by a model change: under L1 alone, a knock-out went to local vol, and the test's six-month up-and-out moved from 3.30 (SLV) to 3.03.

**L4: the GPU** (2026-11-25). The knock-outs run in the IR's paths, so every kernel compiled from them takes them: price, tangent, adjoint, and multilevel's conditioned coarse path.
- **The operation.** `Op::InvNcdf`: on the host `inverse_normal_cdf`, on the device `normcdfinv`, as the draws. Its tangent and adjoint are 1/φ(z′), the adjoint guarded against 0 · ∞.
- **The layout.** `PathLayout::knock_out`: one state slot for the weight, `ko()`. Five step-row columns: the flag of a step that reaches a knock-out date, then has_lo, ln lo, has_hi, ln hi. They are finite even where absent.
- **The step block.** It computes `mc::condition_on_survival` operation for operation, then `select`s the step's draw. A step that reaches no knock-out date keeps its draw, its bits, and leaves 1. The branch a select does not take reads 0.5 for N⁻¹, so it stays finite. The block covers Black-Scholes, local vol (the coarse path conditioned after the fine half-step too), Heston and SLV by Euler, where the conditioned draw also drives the variance, and by QE, where the spot's draw given V′ is conditioned.
- **CPU and IR agree to the bit.** The CPU models now condition with the IR's N (`knock_out_detail::ncdf`) and pass the conditioned draw to their own step functions (`local_vol_step`, `heston_log_return`, `slv_step`, generic in the draw's type).

Checked:
- the IR's engine on the CPU against the tape, under all four models: price to 1e-12, risks to 1e-10;
- the GPU's prices against the CPU's, Euler and QE: 1e-9;
- the GPU's risks against the tape: 1e-8;
- the GPU's multilevel with the conditioned coarse path against the CPU's.

**Measured on one V100** (`qm_gpu_mlqmc_conditional_bench 4096 4`; `QM_BENCH_ONLY=daily`): multilevel QMC, 32 replicates × 4,096 points a level, daily up-and-out under the skewed local vol, levels 0..4.

| Estimator | Optimal cost | Time of the run | Time at unit variance |
|---|---|---|---|
| hard | 2,810 | 0.4 s | 7.0e-7 s |
| `knockOutAbove`, coarse conditioned | **364** | 0.9 s | **2.1e-7 s (÷3.4)** |

- QMC gains from the smoother integrand too: level 0's variance falls from 0.37 to 0.14.
- With a select, the knock-out kernel cost 2.2× the hard one per step: it computed N⁻¹ and three N on *every* step, while only one step in 2^l reaches a date on level l.
- **The branch (#380).** The conditioned draw is now computed inside a region of the IR, `If` on the step row's flag, with `Phi`s after it. The flag is the same for every thread of a step, so the threads do not diverge. The values are the same, and so are the bits. The same run takes 0.6 s against 0.9 s, and **the time at unit variance is 1.38e-7 s: ÷5.1 against the hard script** (÷3.4 with the select). Measured again on 2026-12-15 on `main` (one V100, idle beforehand; minimum of three runs), with the select put back for the A/B: 1.50e-7 s at unit variance with the select, **8.34e-8 s with the branch (×1.80)**, against 4.0e-7 s for the hard script (÷4.8); the printed values identical.

**L2a: the library's knock-out products** (2026-11-25). `up-and-out-call`, `double-barrier-call` and `double-no-touch` are written with `knockOutAbove` / `knockOutBelow` and `# greeks: knock-out`:
- **Where the model conditions** (Black-Scholes, local vol), one run gives the price and its greeks, with no smoothing.
- **Heston and SLV** (`auto`'s model for these products on SPY): the price comes from the conditioned run, and the greeks from a second run on the thresholds smoothed at the product's measured eps. Below Feller the conditioned greeks have infinite variance (#372).
- **Rough Bergomi and Hull-White** cannot condition: the thresholds give the price, then the smoothed thresholds give the greeks, as before.

The model is resolved up front (`pricing_service._resolved_model`, `auto`'s recommendation on the cached market), so no run is wasted.

**Thresholds.** `ScriptSettings::knock_outs_as_thresholds` (`ScriptRequest.knock_outs_as_thresholds`) writes each knock-out as `if spot() >= L then #knockout = 0 endIf`. This is the hard script, smoothed under `fuzzy`, and the payments are weighted the same way. A knock-out whose level is not known today (a forward start: `barrier * s0`, with s0 fixed on a future date; `knock_out_levels_known_today`, a static check by name) makes every knock-out its threshold. The info warning `knock_outs_as_thresholds` says so, so `validate_script` and the scripting page never fail on it.

**What the page shows.** Under SLV, `auto`'s choice, the price agrees with the hard script within error, with a smaller error, and the greeks are those of before (smoothed). Under local vol, the greeks are now unbiased and unsmoothed.

**L2b: signed parts, kept for the shark-fin only.** What is paid where the barrier is touched needs the unconditioned paths: E[1{hit} f] = E[f] − E[1{alive} f]. The conditioned paths never touch the barrier, and no weight can bring back paths the conditioned law gives no mass. Hence `Template.parts`: signed "# part: ±" sections after the script, with the same terms and dates. `render_parts` renders them, and `pricing_service._price_parts` prices each as a library script (a knock-out part as L2a does) under the one model the product's script resolves to, on its own seed. `_signed_sum` adds the price, the greeks and the risks with their signs, the errors in quadrature. Every other use of the product (portfolios, their xVA, risk profiles) reads the one hard script.

Measured on the synthetic surface (six months, daily closes, 8,000 paths; local vol's error is its multilevel target's):

| Product | Error, parts / hard script, local vol | Same, SLV |
|---|---|---|
| one-touch | 0.120 / 0.018 | 0.183 / 0.162 |
| down-and-in put | 0.0081 / 0.0011 | 0.028 / 0.024 |
| barrier reverse convertible | 1.11 / 1.34 | 0.29 / 0.17 |
| bonus certificate | 1.31 / 1.41 | 0.46 / 0.43 |
| shark-fin | 0.010 / 1.00 | **0.26 / 0.46** |

The prices agree with the hard script within error.
- **The knock-ins lose.** A knock-in is one large part less another. Under local vol the multilevel target is relative to each part's price (the one-touch's knock-out part is worth about 83, the product 13), and under SLV the two runs' variances add up. So they stay on their hard script: no displayed number moves for them (the maintainer's decision, 2026-11-25).
- **The shark-fin wins.** Its unconditioned part is a constant, the rebate, with no variance. At fixed paths (SLV) its error is 1.8 times smaller. Under local vol part of its gain is a tighter target: the knock-out part's price sets it.
- **A closed form for the knock-ins' European part** (the Black-Scholes formula, the surface for local vol and SLV, Heston's formula) would make a knock-in's error its knock-out's. Measured below (#380): the bias is a few bp, but at equal time the route does not win on all four products (it loses under Black-Scholes on each), so it is not adopted and the knock-ins' production route is unchanged.

**The knock-ins' European part: the gap to the closed form (#380, measured 2026-12-15).** `benchmarks/knock_in_european_part.cpp` (`qm_knock_in_european_part`) prices, on one set of paths, each knock-in's hard Monte Carlo, its knock-out part and its European part f, and compares the Monte Carlo of f with f's closed form: the Black-Scholes formula, Heston's by COS, the SVI surface for local vol and SLV. The gap is a bias the closed form would bring into the knock-in (closed form less the knock-out's run), which no path count removes. The four products are the library's, daily closes, s0 the spot:

| Product | Barrier | f, its European part |
|---|---|---|
| one-touch | 0.8 s0 | 100, a constant |
| down-and-in put | 0.7 s0 | the put at s0 |
| barrier reverse convertible | 0.6 s0 | 1000 / s0 puts at s0 (what the note loses if knocked in) |
| bonus certificate | 0.7 s0 | 1000 / s0 puts at 1.2 s0 (what it loses if touched) |

Run: 262,144 Sobol RQMC paths (32 replicates), QE for Heston and SLV. Production's steps: local vol and Heston at 1/252 (the closes), SLV calibrated and priced at 1/504 (`stochastic_vol.SLV_STEPS_PER_YEAR`), its leverage from production's particles (50,000, seed 1) or from the forward PDE (WP 33 P4). The gap is MC(f) − closed form, in implied-vol bp and in % of the knock-in's price; N* is the path count at which the hard knock-in's standard error falls to the gap, so beyond it the closed form's bias dominates.

SPY of 2026-12-04 (`benchmarks/data/slv_spy_2026-12-04.txt`), T = 1.035, Heston with Feller ratio 0.18:

| Model | Product | Knock-in ± se | Gap, bp ± se | Gap / knock-in | Gap / its se | N* |
|---|---|---|---|---|---|---|
| Black-Scholes | down-and-in put | 7.695 ± 0.027 | −0.1 ± 0.1 | −0.03 % | −0.1 | 4.6e7 |
| local vol | down-and-in put | 31.18 ± 0.037 | **+4.7 ± 0.6** | +0.42 % | +3.6 | 2.0e4 |
| local vol | barrier reverse convertible | 31.98 ± 0.066 | +4.7 ± 0.6 | +0.57 % | +2.7 | 3.5e4 |
| local vol | bonus certificate | 69.84 ± 0.095 | +4.7 ± 1.0 | +0.17 % | +1.3 | 1.6e5 |
| Heston | down-and-in put | 31.49 ± 0.079 | −3.1 ± 2.1 | −0.27 % | −1.1 | 2.2e5 |
| Heston | bonus certificate | 70.62 ± 0.17 | −2.9 ± 3.9 | −0.10 % | −0.4 | 1.5e6 |
| SLV, particles | down-and-in put | 32.71 ± 0.078 | −3.7 ± 2.0 | −0.32 % | −1.3 | 1.5e5 |
| SLV, particles | barrier reverse convertible | 33.69 ± 0.12 | −3.7 ± 2.0 | −0.43 % | −1.2 | 1.8e5 |
| SLV, particles | bonus certificate | 73.45 ± 0.18 | −4.2 ± 3.9 | −0.15 % | −0.6 | 7.4e5 |
| SLV, forward PDE | down-and-in put | 32.75 ± 0.072 | −1.6 ± 2.0 | −0.13 % | −0.6 | 7.0e5 |
| SLV, forward PDE | barrier reverse convertible | 33.79 ± 0.12 | −1.6 ± 2.0 | −0.18 % | −0.5 | 9.8e5 |
| SLV, forward PDE | bonus certificate | 73.54 ± 0.17 | −5.6 ± 3.8 | −0.20 % | −0.9 | 3.6e5 |

- **The one-touch has no gap**: its f is a constant, the Monte Carlo of a discounted constant is exact. Its closed-form route is free of bias under every model.
- **Black-Scholes**: no gap (the log step is exact in law).
- **Local vol**: +4.7 bp at both strikes, the Dupire grid against its own surface and the Euler step (`slv_repricing`'s "LV − surface" at the same maturity: +4 to +5.5 bp). It is a floor no SLV calibration goes below.
- **Heston**: QE's bias against COS is within the noise at 262k paths (≤ 1.1 se).
- **SLV with the particles, the site's calibration**: over calibration seeds 1 to 4 the put at s0 is −3.7, +1.0, −5.1 and −4.5 bp from the surface (± 2.0), the put at 1.2 s0 −4.2, +0.7, −6.0 and +0.8 bp (± 3.9): at most 0.45 % of the knock-in's price, within 2 standard errors at 262k paths. The bias would dominate beyond some 80,000 paths on the worst seed, 1.5 million on the median one. What is left is the seed-to-seed noise of #454 (about ± 3 bp here) on a small negative mean, near local vol's own floor of the opposite sign.
- **SLV with the forward PDE**: −1.6 ± 2.0 bp at s0, −5.6 ± 3.8 bp at 1.2 s0, the noise as well, with no seed.
- On the flat case (25 %, Heston with Feller ratio 0.17): particles −0.2 bp at s0 and −9.9 ± 3.6 bp at 1.2 s0, the PDE −1.8 and −2.1 bp; Black-Scholes, local vol and Heston ≤ 0.7 bp.
- **The steps matter.** A first run of this bench calibrated the particles at 0.02 and priced at 1/252, not production's 1/504 for both: it put the particle SLV 17 to 26 bp low at s0 on SPY and 55 to 62 bp on the flat case. That was the mismatch between the leverage's step and the pricing's, not the calibration (the #454 sweep found the same, `benchmarks/results/2026-12-15-454-slv-particle-sweep.md` on its branch). The bench now defaults to production's steps.

**What it decides (left to the maintainer).** With production's steps, the closed form of the European part is within a few bp of every model's own Monte Carlo: none for Black-Scholes and the one-touch, Heston's QE within the noise, local vol +4.7 bp (its Dupire grid's floor, 0.2 to 0.6 % of the knock-in), SLV a few bp either way with the particles (their seed noise, #454) or with the PDE. So the closed form would make a knock-in's error its knock-out part's, at the price of a bias of that size, which dominates the hard knock-in's error only beyond some 10^5 paths (local vol: 2 to 4 × 10^4). Whether that trade is worth a production change (signed parts with a closed-form part, as the shark-fin's rebate) is the maintainer's call. Nothing changed in production: the knock-ins stay on their hard script.

Run: `build-cuda/qm_knock_in_european_part case=benchmarks/data/slv_spy_2026-12-04.txt [calibrator=pde] [cseed=n]`, `case=flat` for the flat surface (under 40 s on 8 threads, most of it the particle calibration at 1/504 on the CPU). The output of the four runs is in `benchmarks/results/2026-12-15-knock-in-european-part.txt`.

**The maintainer's condition, measured: error at equal time (#380, 2026-12-15).** On 2026-12-15 the maintainer approved the closed-form route on one condition: its error at equal time must be smaller on all four products. The closed form costs nothing and has no error, so the new route's error is the knock-out part's alone. `benchmarks/knock_in_equal_time.cpp` (`qm_knock_in_equal_time`) prices each knock-in's hard script and its knock-out part (`knockOutBelow` at every close, the conditioned step) under the same model, at the Pricing page's defaults: 50,000 paths, Sobol RQMC with Philox, production's steps (closes; SLV at 1/504 on production's particles), on SPY 2026-12-04. Each figure is pooled over 8 seeds: the mean of the reported variances, because one 16-replicate variance alone is ±36 %. The gain is the variance per unit of time, `(se_hard² t_hard) / (se_KO² t_KO)`; above 1 the new route wins, and the error at equal time falls by its square root. The values are the same on CPU and GPU, bit for bit, so only the times differ:

| Model | one-touch | down-and-in put | barrier reverse convertible | bonus certificate |
|---|---|---|---|---|
| Black-Scholes, CPU / GPU | 0.74 / 0.67 | 0.76 / 0.67 | 0.75 / 0.63 | 0.80 / 0.73 |
| local vol | 0.81 / 0.83 | 1.04 / 1.05 | 0.76 / 0.78 | 1.09 / 1.11 |
| Heston (QE) | 0.84 / 0.79 | **1.92 / 1.79** | 1.01 / 0.87 | 1.28 / 1.23 |
| SLV (QE, particles) | 1.02 / 0.88 | **2.18 / 1.96** | 1.03 / 0.88 | 1.42 / 1.18 |

- **Why it loses.** The conditioned step costs 1.15 to 3.3 times the hard step (CPU 0.23 s against 0.07 s under Black-Scholes; GPU 6 ms against 2 ms). Every step reaches a close, so every step computes the conditioned draw (N⁻¹ and three N). The variance falls by only 1.2 to 2.6 times, because a knock-in's knock-out part is the larger quantity: the one-touch's is worth 70 to 79, the product 15 to 25. The knock-outs of §26.4 won (÷4.8 at unit variance on the GPU) because their whole price is the conditioned part.
- **Where it wins.** The down-and-in put under Heston and SLV (×1.8 to 2.2: error at equal time ÷1.34 to 1.48), and the bonus certificate under Heston and SLV (×1.2 to 1.4). Local vol is even on both.
- **Decision: not adopted.** The condition fails on all four products: under Black-Scholes each one loses (×0.63 to 0.80), and the one-touch and the reverse convertible lose or break even under every model. The knock-ins stay on their hard script. A per-model route (the put and the bonus certificate under Heston and SLV, `auto`'s model on SPY) would win, with the bias above (a few bp). It would need the closed form's greeks and risks under each model, summed label by label with the knock-out part's. It is left to the maintainer, on #380.


**Step 1 under Heston, through the API: price and greeks (#380, 2026-12-15).** The maintainer then approved the per-model route under Heston for the down-and-in put and the bonus certificate, provided the greeks gain too. It is implemented: `# parts-models: heston` and a `# closed-form:` part in each script (`product_templates.closed_form_of`), the European part priced by `heston_closed_form_on_curve` (`heston_vanilla` in `curve_closed_forms`: COS on F(T) and DF(T), its risks by central differences, the pillars through the curve's weights) and summed label by label with the knock-out part's Monte-Carlo risks (`pricing_service._closed_form_part`; a risk or greek it cannot give is an error). `benchmarks/knock_in_heston_route.py` times both routes end to end through `price_scripted_product` on SPY 2026-12-04 (the frozen fixture, Heston fit Feller ratio 0.18), the page's request (50,000 paths, Philox, AAD, 1 year), 8 seeds, gain = `(se_old² t_old) / (se_new² t_new)` with t the route's wall time:

| Product (CPU / GPU) | price gain | delta gain | route time old → new |
|---|---|---|---|
| down-and-in put | **1.62 / 1.59** | 0.83 / 0.82 | 1.86 → 2.28 s / 45 → 56 ms |
| bonus certificate | **1.26 / 1.23** | 0.96 / 0.94 | 2.04 → 2.17 s / 43 → 47 ms |

- **The delta does not gain.** SPY's fit breaks Feller, so the knock-out part's greeks cannot be taken on its conditioned step (infinite variance, #372): `_knock_out_library` takes them from a second run with the knock-outs as smoothed thresholds, the same estimator the hard script's greeks use. Its delta error is the hard script's (0.0071 against 0.0072 for the put; 0.0214 against 0.0217 for the bonus), and the route costs the conditioned price run on top. The closed form's exact delta removes the European part's noise only, a small share. There is no vega under Heston, and the variance-parameter risks are withheld below Feller on this branch (#648 computes them by common-random-number bumps).
- **Decision: shipped under Heston (the maintainer, 2026-12-15).** The price gains (x1.23 to 1.62 in variance x time; at the page's 50,000 paths its standard error is 29 % lower for the down-and-in put and 14 % for the bonus certificate, for 6-23 % more CPU time) and both routes are unbiased, the closed form being exact for the model; the delta's standard error is unchanged (it comes from the knock-out part), so its efficiency loses 4-18 % through the extra time. The maintainer chose the price's precision. Above Feller the knock-out's greeks would come from the conditioned step itself, so the route may win there too (not measured); SPY's fits are below.
- **Remeasured at the relative width (2026-12-16, before merging #675).** The merge with #649 makes the knock-out part's smoothing width 0.3 % of the initial level (2.18 on the fixture's spot of 728.08) instead of #663's absolute 1 (0.137 %): 2.2 times wider. The same bench (8 seeds; times under other load than the table above, so only the ratios compare):

  | Product (CPU / GPU) | price gain | delta gain | delta error, page |
  |---|---|---|---|
  | down-and-in put | **1.72 / 1.78** | 0.90 / 0.93 | 0.0048 (0.0071 at 0.137 %) |
  | bonus certificate | **1.23 / 1.26** | 0.95 / 0.97 | 0.0148 (0.0214 at 0.137 %) |

  The price does not depend on the width: under Heston below Feller it is the conditioned knock-out's, unsmoothed, whatever `# greeks:` says (the same to every digit at the three widths below). The delta's bias, 16 paired seeds through the new route on GPU, at widths 0.05 / 0.137 / 0.3 %: put -0.15769 ± 0.00267 / -0.15765 ± 0.00182 / -0.15654 ± 0.00107; bonus 0.63591 ± 0.00859 / 0.63585 ± 0.00549 / 0.63272 ± 0.00295. From 0.05 to 0.3 % the delta moves by 0.0012 (put) and 0.0032 (bonus), within its noise and under a quarter of the page's error (0.23 and 0.22 errors), the half-an-error rule's bound (§5). The relative width is kept: the delta's page error is a third lower for no measurable bias.
- **Checked.** The closed form against Fang and Oosterlee's T = 1 value (5.785155434, to 1e-9), parity, its pillar risks against bumps, its parameter derivatives against a ten-times-finer difference, the Black-Scholes limit (`tests/testCurveClosedForms.cpp`); against the Monte Carlo of its own script, price and every risk after Richardson's extrapolation of the Euler risks over 252 and 504 steps, and the new route against the hard script on every risk row (`api/tests/test_knock_in_closed_form.py`).

Run: `.venv/bin/python benchmarks/knock_in_heston_route.py device=cpu|gpu seeds=8`.

Run: `build-cuda/qm_knock_in_equal_time case=benchmarks/data/slv_spy_2026-12-04.txt [device=gpu] [repeats=8] [paths=50000]` (about 3 min on the CPU, mostly the SLV calibration; the GPU run compiles each script once). Output: `benchmarks/results/2026-12-15-knock-in-equal-time.txt`.

Tests: `tests/testKnockOut.cpp`:
- one date against the closed form;
- monthly dates and the corridor against the hard script, with a smaller error;
- local vol against the hard script;
- the adjoint delta against the bump (Black-Scholes and local vol);
- the truncated draw;
- the level's rules;
- the refusals.

`api/tests/test_knock_out_api.py`: model `auto`, the price against the hard script on the same model, a delta with no warning, the refusal under Heston.

### 26.5 Milstein on every step but the one into a date (#371, 2026-11-25)

**Why β stayed at 0.5.** The conditioned estimators (`lastStep*`, the bridge survivals, the knock-outs of §26.4) remove the indicator, but Giles's h^{3/2} for a digital needs a scheme of strong order 1. Log-Euler leaves an O(h^{1/2}) gap between the fine and the coarse spots, and the weight's slope grows as 1/(σ√h). Milstein is strong order 1 for a scalar SDE (local vol: one Brownian motion, so no Lévy area), but its (z² − 1) term makes the step non-lognormal, and every closed form over the step into a date needs a lognormal step. So the model refused them together.

**The step.** `LocalVolSimModel::set_milstein_before_dates` (`ScriptModelSpec::milstein_before_dates`): Milstein on every step, except the steps that reach a product date, which stay log-Euler.
- The closed forms, the knock-outs' conditioned draw and multilevel's coarse conditioning still apply. They only read the step into a date.
- With a bridge survival, which is computed on every step, the coarse path is not conditioned.
- CPU only at first, as Milstein; on the device since M1 (below).

**The antithetic estimator (Giles & Szpruch 2014)** is not for local vol. In one dimension, the leading term of the fine-coarse gap, σσ′ ΔW₁ΔW₂, is symmetric in swapping the two fine increments, so the swap does not cancel it. The estimator replaces the Lévy area of a *truncated* Milstein in two or more dimensions: Heston and SLV, once they have a Milstein step.

**Measured** (`qm_mlmc_conditional_bench 200000 6 {euler|milstein|before}`; `QM_BENCH_GRID` reads a market grid, strikes scaled to a spot of 100). Fixed levels 0..6, 0..4 for the daily products. The cost is (Σ √(V_l C_l))² over those levels.

*Skewed 5 × 3 surface (C¹ in strike):*

| Product | β log-Euler | β Milstein (every step) | β Milstein before dates | Cost, Euler / before |
|---|---|---|---|---|
| vanilla `lastStepCall`, coarse conditioned | 1.02 | refused | **2.06** | ÷3.1 |
| digital `lastStepDigital`, coarse conditioned | 0.50 | refused | **1.45** | ÷7.2 |
| daily up-and-out `knockOutAbove`, coarse conditioned | 0.46 | refused | **1.47** | ÷1.3 (level 0 dominates) |
| vanilla, Asian, weekly lookback (hard) | 1.05, 1.02, 1.03 | 2.04, 1.98, 2.03 | 2.09, 2.02, 2.04 | |
| daily up-and-out (hard) | 0.53 | 0.98 | 0.95 | ÷1.2 |
| continuous up-and-out `survivalBelow` | 0.56 | 0.52 | 0.55 (not conditioned) | |

The conditioned digital and knock-out reach Giles's 1.5. With β > γ = 1, the adaptive cost becomes O(ε⁻²) instead of about ε^{-2.5}, so the gains grow as the target tightens.

*SPY's production grid* (snapshot of 2026-11-24, 100 × 50, C¹ in strike):

| Product | β log-Euler | β Milstein (every step) | β Milstein before dates | Cost, Euler / before |
|---|---|---|---|---|
| vanilla (hard) | 0.87 | 1.21 | 1.19 | ÷1.5 |
| vanilla `lastStepCall`, coarse conditioned | 0.85 | refused | 1.17 | ÷1.5 |
| digital `lastStepDigital`, coarse conditioned | 0.39 | refused | **0.94** | ÷2.9 |
| daily up-and-out `knockOutAbove`, coarse conditioned | 0.45 | refused | **1.21** | ÷1.3 |
| Asian, weekly lookback (hard) | 0.90, 1.03 | 1.46, 1.36 | 1.50, 1.63 | ÷1.4, ÷1.1 |
| daily up-and-out (hard) | 0.45 | 0.53 | 0.97 | ÷1.2 |

- **§9.3's pathology is gone.** Milstein no longer makes the coupling worse on SPY: the vanilla's β is 1.21 against 0.41 on 2026-11-12, on the bilinear grid. The C¹ grid (WP 27 §14.15) removed the jumps of ∂σ/∂S that broke it.
- **The prices agree** between the schemes within error.
- **Still short of the theory.** SPY's β stays below the toy surface's (vanilla 1.2 against 2). The vanilla's V_l plateau at level 4 (0.70, 0.71) in both Milstein variants, so the grid still slows the decay. To check: the strike range's edges, where the flat extrapolation drops ∂σ/∂S to 0 (−32 %, +40 % of the spot), and the linear interpolation in maturity.

**On the GPU (M1, 2026-11-25).** The step is in the IR's price paths:
- `DeviceModel::milstein_before_dates`, and `PathLayout::milstein` with a step-row column, 1 on a step that reaches no date.
- The local-vol step adds Milstein's term inside a region on that column, as `mc::local_vol_milstein_step`: `GridSlope` is the lookup's slope, the same bits.
- The GPU's prices are the CPU's to 1e-9, and its multilevel with the conditioned coarse path is the CPU's within error.
- ~~The risk kernels refuse~~ Since M2 (#725, 2026-12-17, WP 27 § #725) the risk kernels take the step too: the slope's reverse rule (`GridCurv` on the device, `GridSlopeAccum` written with the vol's trail pairs) and its second order on the host (`GridThird`, `GridCurvAccumDir`). The GPU's adjoint is the tape's within `cpu_gpu_tolerance.hpp` on the 80 one-asset library scripts (risks 1.4e-14 of the largest).

Measured on one V100 (`qm_gpu_mlqmc_conditional_bench 4096 5`, `QM_BENCH_SCHEME=before`, `QM_BENCH_GRID` for SPY): multilevel QMC with the coarse path conditioned, levels 0..5, 32 replicates. The table gives the time at unit variance, log-Euler against Milstein before the dates:

| Product | Skewed surface | SPY's grid |
|---|---|---|
| digital `lastStepDigital` | 3.5e-7 → 4.4e-8 s (**÷7.8**) | 2.8e-6 → 1.8e-6 s (÷1.6) |
| vanilla `lastStepCall` | 1.2e-9 → 2.3e-10 s (**÷5.3**) | 3.5e-8 → 3.3e-8 s (≈) |
| continuous up-and-out `survivalBelow` | 7.4e-8 → 7.1e-9 s (**÷10**) | 1.2e-7 → 1.5e-7 s (×0.8) |
| daily up-and-out, hard | 1.8e-6 → 1.3e-6 s (÷1.3) | 1.9e-6 → 2.3e-6 s (×0.85) |
| daily up-and-out, `knockOutAbove` | 3.5e-7 → 2.4e-7 s (÷1.5) | 6.5e-7 → 5.0e-7 s (÷1.3) |

The scheme does what Giles promises on a smooth grid, and SPY's grid held it back: the grid's maturity jumps, found and fixed below (2026-12-17).

Tests:
- `Mlmc.MilsteinBeforeTheDatesKeepsTheClosedFormsAndLiftsBeta`: the conditioned digital's β above 1.2, against below 0.8 for log-Euler; the same price; the coarse conditioning declined with a bridge survival; the device declines.
- The bench's runs above.

**SPY's grid: the maturity jumps (#371 b, 2026-12-17).** Why SPY's β stayed below the theory.

*The cause.* The eSSVI surface interpolates θ, ψ and ρψ linearly in T between its slices (`market/essvi.hpp`), so ∂w/∂T is piecewise constant and σ_loc jumps in T at every slice. `build_local_vol_grid` keeps the jump: one column at T_i, the next at T_i (1 + 1e-9) (`maturities_t`). On SPY's grid of 2026-12-16, at the 0.093 slice, σ_loc goes from 0.295 to 0.143 at 120 % of the spot, and from 0.606 to 0.464 at 80 %. A step reads σ_loc at its end. A jump in a coarse step's first half is therefore read by the coarse step and only by the fine path's second half: a gap of order Δσ √h between the fine and coarse spots, whatever the scheme, so V_l ∝ h and β ≤ 1 asymptotically. The skewed 5 × 3 surface has no jump, hence its β of 2.

*The hypotheses, measured.* `qm_mlmc_conditional_bench 200000 6 before`, PCG32, seed 11, on SPY's production grid (QM_OPTION_DATA=chain_iv, eSSVI, snapshot 2026-12-16, 100 × 50, strikes scaled to a spot of 100) and on variants rebuilt from its 15 eSSVI pillars by `build_local_vol_grid` with flat forwards. The rebuilt grid gives the production grid's β to 0.01. Columns: β of the hard vanilla, of the conditioned `lastStepDigital`, of the conditioned daily `knockOutAbove` (levels 0..4).

| Grid | vanilla | digital | daily knock-out |
|---|---|---|---|
| production | 1.44 | 0.81 | 1.52 |
| rebuilt | 1.44 | 0.82 | 1.50 |
| edges at k = ±1.5 instead of the quoted band (254 strikes) | 1.44 | 0.82 | 1.50 |
| 400 strikes | 1.44 | 0.82 | 1.50 |
| 400 maturities, jumps kept | 1.44 | 0.82 | 1.50 |
| 400 equally spaced maturities: each jump spread over 0.01 y | 1.86 | 1.27 | 1.53 |
| σ_loc frozen at T = 0.5: no dependence on T | **2.09** | 1.39 | 1.52 |
| slices moved onto level 0's steps (multiples of 366/365/13) | **2.01** | 1.40 | |
| the same slices 0.37 of a step off | 0.59 | 0.00 | |
| production, a step ending at each jump (below) | **2.03** | **1.42** | 1.50 |

Neither the edges nor the strike or maturity resolution moves β. The jumps in T explain all of the gap: with the grid's time dependence removed, or the jumps on step ends, the vanilla reaches 2 and the conditioned digital Giles's 1.5 (1.45 on the skewed surface). With the same slices put off the steps, V_l halves per level (0.30, 0.15, 0.075 on levels 4 to 6). The daily knock-out is not affected: its level-0 steps already end at every close.

*The fix, behind the same switch.* With `set_milstein_before_dates`, `LocalVolSimModel::init` adds the left column of each jump strictly inside the product's life to the step grid, before the levels split it (`with_maturity_jumps`). The step ending at T_i reads the left column and the next one the right one, on every level alike. A jump within an hour (`TIMELINE_EPS`) of an existing point is not added, so no date moves. Log-Euler, the default, is unchanged: no displayed number moves. The device reads the model's timeline, so the GPU follows with no kernel change (the embedded script kernel is not touched: the GPU kernel cache stays warm).

Cost on SPY's grid, same bench, (Σ √(V_l C_l))² over levels 0..6, then over the corrections 1..6 alone:

| Product | log-Euler | before | before + jump steps |
|---|---|---|---|
| vanilla (hard): β, total, corrections | 0.99, 9.10e3, 3.14e3 | 1.44, 3.45e3, 458 | **2.03**, 4.22e3, **202** |
| digital, conditioned | 0.43, 5.33e5, 3.40e5 | 0.81, 1.09e5, 3.41e4 | **1.42**, **9.09e4**, **1.09e4** |
| daily knock-out, conditioned (levels 0..4) | 0.54, 4.33e4, 7.61e3 | 1.52, 3.48e4, 4.33e3 | 1.50, 3.40e4, 3.90e3 |

- On a one-year product, 11 slices fall before the date: level 0 goes from 13 to 24 steps. The vanilla's total over fixed levels 0..6 is 22 % higher, because level 0 dominates it. Its corrections are 2.3 times cheaper. With β > γ = 1, the adaptive cost is O(ε⁻²), so the gain grows as the target tightens.
- The prices agree within error: vanilla 9.4385 ± 0.0232 (log-Euler 9.4783 ± 0.0248), digital 60.94 ± 0.09 (61.06 ± 0.10).

On one V100 (`qm_gpu_mlqmc_conditional_bench 4096 5`, `QM_BENCH_SCHEME=before`, SPY's grid, coarse path conditioned, 32 replicates). The bench's optimal cost, then β, with log-Euler / before / before + jump steps. QMC's β over 32 replicates is noisy:

| Product | Optimal cost | β |
|---|---|---|
| digital `lastStepDigital` | 2885 / 379 / **330** | 0.40 / 0.95 / **1.19** |
| vanilla `lastStepCall` | 13.5 / 3.22 / 3.20 | 0.74 / 1.11 / **1.76** |
| continuous up-and-out `survivalBelow` | 243 / 63.6 / **46.9** | 0.67 / 0.97 / **1.51** |
| daily up-and-out, hard | 3769 / 2479 / 2012 | 0.75 / 1.00 / 1.00 |
| daily up-and-out, `knockOutAbove` | 635 / 289 / 306 | 0.65 / 1.49 / 1.34 |

**Switched (maintainer's option A, #725, 2026-12-17).** Proposed after #371 b, the switch waited on two things: the GPU's risk kernels (done by M2, WP 27 § #725, 15 to 46 % more per adjoint path) and the maintainer's call on the default's numbers, which move within their error. Option B, a C¹ interpolation of θ, ψ and ρψ in T (β 1.86 with no extra step, every local-vol price moved), was not taken.

**§ #725: the page's route.** `pricing_service._step_scheme` asks `price_script` for `milstein_before_dates` when the route is multilevel under local vol on one underlying (`mlmc` 'auto', the page's default, or 'on'), unless the request asks for Milstein on every step (`milstein`). The price, its AAD risks (the GPU's multilevel adjoint, or the CPU tape when the GPU declines) and the second order all run under the same scheme. The plain engine (`mlmc="off"`), early exercise (no multilevel: the binding drops the flag when the product has an exercise) and the portfolio's marks keep log-Euler. The diagnostics say "Milstein before the dates" in the model note, and the page's method text names the scheme from them. `kernel_warmup` asks for the same compiled kernels (the IR's Milstein region makes them other kernels), and the page warm-up prices `page_requests.json` through the route itself; no page request changed, so `page_requests.json` did not.

Why it holds: Giles & Szpruch (kbase `arxiv-1212.1377`, §8) give β = 2, γ = 1 for Milstein on a scalar SDE with a Lipschitz payoff, the case where multilevel QMC puts its cost on the coarsest levels; Higham (`arxiv-1505.00965`, §5) recalls that the coupling's bound comes from strong convergence, both paths close to the true one, which a σ_loc jump read differently by the fine and coarse steps breaks (#371 b, above).

**Item 3: a jump within an hour of a point.** `with_maturity_jumps` left out a jump within `TIMELINE_EPS` of a point already on the grid (canonical_timeline would have merged the two). A point up to an hour *after* the jump then ended a step that read the right column over its whole length, while the fine sub-steps before the jump read the left one: the O(Δσ √h) gap again, for that slice. It is not rare: the chain's expiries are stored at 23:00 for some slices, one hour before the next midnight, and a daily product has a date there. On AAPL's grid of 2026-12-17 (11 jumps), five slices sit exactly one hour before a daily close and were left out for every daily product. The jump now gets its own point whatever its distance (only a point on the jump to 1e-12 y stands for it); the extra step is shorter than an hour, and `event_indices` takes the closest point, so no date moves. Fixed levels 0..5, 20,000 paths, PCG32, the page's scripts on AAPL's grid (CPU, `simulate_mlmc_fixed`), old rule / new rule:

| Product | level-0 steps | V_1 .. V_5 | β |
|---|---|---|---|
| asian-in-call | 262 / 263 | 0.0686, 0.0296, 0.0145, 0.00663, 0.00346 / 0.0178, 0.00430, 0.00121, 0.000280, 0.0000788 | 1.08 / **1.96** |
| up-and-out-call (daily `knockOutAbove`) | 356 / 361 | 1.88, 0.853, 0.324, 0.143, 0.0289 / 1.72, 0.571, 0.236, 0.102, 0.0252 | 1.46 / 1.47 |

On SPY's grid of the same day no jump fell within the hour of a point on the page's products; whether a slice at 23:00 does is a matter of rounding at exactly one hour, which the rule no longer depends on.

**Measured on the page's requests** (`api/app/page_requests.json`, the 35 local-vol variants of one underlying that run multilevel: no American, chooser and compound run the plain engine and keep their bits), SPY and AAPL, the production market read only from data-ingest (`QM_OPTION_DATA=chain_iv`, eSSVI, 100 × 50 grids, snapshot of 2026-12-17), the page's body (50,000 paths' target, Sobol, AAD greeks, `device` auto: the GPU's multilevel adjoint), before = log-Euler, after = the switch:

- **β** (the engine's regression over levels 0..2 to 0..6, noisy on three levels): median 0.43 → 1.49 on SPY, 0.83 → 1.49 on AAPL. SPY's vanilla 0.12 → 1.74, call spread −0.58 → 2.03, forward-start 0.28 → 2.82, the daily knock-ins and touches 0.1-0.6 → 1.3-1.8.
- **Cost at the page's target** (0.2 % of the price at 50,000 paths): 25 of SPY's 35 products and 26 of AAPL's already met it with the minimum 1,024 points a level and replicate on levels 0..2, before and after; their cost is level 0's, 4 % more steps (the jump steps: 11 more on 252). Where the variance set the points, the work (Σ points × steps) fell: SPY's accumulator ÷4.1 (levels 0..6 → 0..5), digital put ÷2.9, down-and-in put ÷2.6, double no-touch ÷2.6, globally floored cliquet ÷1.8, one-touch ÷1.7, corridor variance swap ÷1.5, double barrier ÷1.5; AAPL's accumulator ÷3.5, double no-touch ÷2.1, globally floored cliquet ÷1.9, one-touch ÷1.6. Two rose on SPY: the variance swap ×3.2 (levels 0..2 → 0..4) and the volatility swap ×1.3 (0..3 → 0..4). Log-Euler stopped there on a remaining-bias estimate of 0.161 and 2.31 (targets 0.194 and 2.37), Milstein's level corrections decay with a smaller α (0.80) and its runs stop at 0.063 and 0.50: the price is more exact, its cost higher.
- **Wall time** of the route end to end (market read from a warm process, calibration, the GPU's multilevel price and risks; kernels compiled), quiet V100s, 2026-12-17 18:00: median per product 0.30 → 0.31 s on SPY and 0.33 → 0.34 s on AAPL for price and first-order risks, 0.37 → 0.42 s and 0.39 → 0.44 s with the second order. The sum over the 35 products: SPY 52.5 → 40.0 s, AAPL 24.7 → 16.3 s (first order). Faster where the variance set the points: SPY's corridor variance swap 16.9 → 13.2 s (still heavy: #756), accumulator 11.4 → 6.5 s, shark-fin 6.8 → 4.4 s, down-and-in put 2.0 → 1.0 s; AAPL's accumulator 9.9 → 2.5 s. Slower: SPY's variance swap 0.66 → 2.74 s and volatility swap 1.16 → 2.32 s (the extra levels above), one-touch 0.85 → 1.35 s, range accrual 0.92 → 1.17 s, Athena 0.71 → 0.92 s with the second order. Same bits on a second pass (run-to-run determinism).
- **Prices moved within their error**: |after − before| / √(se_b² + se_a²) has a median of 0.53 (SPY) and 0.41 (AAPL), at most 1.78 (SPY's Athena autocall, 955.21 ± 0.38 → 956.15 ± 0.36) and 1.59; none above 2 in 70. Every move is inside the multilevel target (the RMS error, bias included, of 0.2 % of the price). The page's headline numbers that moved most against their own error: SPY Athena +0.94 (+0.10 %), shark-fin +0.036, cliquet +0.074, European put −0.073 (−0.17 %), volatility swap −4.04 (−0.24 %), accumulator +0.35 (+0.23 %); AAPL double barrier +0.022, double no-touch +0.046.
- **Greeks moved within their error**: delta, rho, gamma, vanna and volga, 350 pairs on both underlyings: median |z| 0.34 to 0.66 per greek, 7 above 2 (largest: SPY bonus certificate's volga −8,339 ± 4,986 → +11,564 ± 5,488, 2.7σ, a volga whose error is half its size; SPY asian call's delta 0.4182 ± 0.0015 → 0.4222 ± 0.0010, 2.2σ; SPY shark-fin's delta 0.2103 ± 0.0031 → 0.2023 ± 0.0026, 2.0σ), fewer than the 16 that 350 independent standard normals would put above 2.
- `scripts/page_budget.py` (the CPU fallback of the products on several underlyings, which keep log-Euler): all 12 within budget, the largest 2.79 s of 15 s (dispersion swap).

Tests:
- `Mlmc.MilsteinBeforeTheDatesStepsOnTheMaturityJumps`: on a grid flat in S with three jumps in T, the fine and coarse paths agree to rounding on every level (V_l < 1e-20; measured 1.6e-27 to 1.3e-26), against up to 24 for log-Euler on the same draws; a step ends at each jump's left column.
- `GpuScriptsTest.MilsteinBeforeTheDatesStepsOnTheGridsMaturityJumps`: the GPU's price on such a grid is the CPU's within `cpu_gpu_tolerance.hpp`. `GpuScriptsTest.MilsteinBeforeTheDatesGivesTheCpuNumbers` uses that tolerance too, instead of 1e-9: measured gaps 0, 1.5e-16 and 0.

### 26.6 Autocall triggers: the redemption as a knock-out's rebate, no path splitting (#370, L1 to L3, 2026-12-03)

**The question.** An autocall's triggers are indicators at dates, as a daily barrier's are (§26.3). #370 proposed path splitting (Burgos & Giles 2012): at each date, the step into the date is split into its trigger and no-trigger branches, each drawn conditionally and weighted by its probability. It asked for two things to be measured first: the cost of splitting against the variance it removes, and how much the last date alone gives.

**Measured** (`qm_mlmc_conditional_bench 200000 6 {euler|before} phoenix`). The setup:
- the skewed local vol of §26, PCG32, fixed levels 0..6;
- the library's `phoenix-autocall` with its levels on 100: autocall 100, coupon barrier 70 with memory, protection 60, two years, semi-annual;
- the coarse path conditioned on the fine one in every smoothed row;
- cost = (Σ √(V_l C_l))².

The first three rows are the bench's cases. They were first measured on a temporary patch, then with L1's `knockOutAbove(L, R)`: the same numbers to the last digit. The last row needs the weight in the script, so it was measured on the patch only (the comment on #370).

| Writing | Price, log-Euler | β, cost: log-Euler | β, cost: Milstein before dates |
|---|---|---|---|
| hard (the library's) | 979.47 ± 0.48 | 0.55, 29.5 M | 0.95, 8.36 M |
| last date by `lastStepDigital` / `lastStepPut` | 979.45 ± 0.46 | 0.59, 20.8 M (÷1.4) | 0.99, 5.33 M (÷1.6) |
| + the autocall as `knockOutAbove(100, redemption)` | 979.27 ± 0.41 | 0.59, **11.8 M (÷2.5)** | **1.31, 2.35 M (÷3.6)** |
| the same without memory, the coupon in closed form too | | 0.59, ÷1.08 more | 1.44, ÷1.14 more |

What it says:
1. **The autocall trigger needs no splitting.** Its branch ends the product, and its payment is known before the step. So it is a knock-out whose rebate is paid at the date with the probability of the knocked-out side. Unbiased, one path, no extra draw. It is most of the gain.
2. **The last date alone** (the European knock-in at the protection) gives ÷1.4 to ÷1.6.
3. **The coupon barrier is not worth splitting.** Without memory, its coupon given survival has a closed form, which is the best a split could do with no cost and no roulette noise: 8 to 14 % more. The memory makes the split necessary, and its branches or Russian roulette would cost more than that.
4. **β reaches 1.3 only with Milstein before the dates** (§26.5; the page's multilevel route since #725, 2026-12-17). Under log-Euler the gain is a constant ÷2.5.
5. **The rebate must be paid on the weight's difference.** The first attempt paid R · d / (1 − d) from `lastStepDigital` on the weighted payment, and it was biased (−2 % on level 0, worse on the finer levels). A path whose survival falls below 1e-14 is dead (§26.4), and its rebate, almost R, went with it.

**L1: the language.** `knockOutAbove(L, R)` / `knockOutBelow(L, R)`. The rebate R is paid at the date where the path is knocked out:
- `prepare_knock_outs` writes `#knockout_before = #knockout` before the knock-out and `pays R * (#knockout_before - #knockout)` after it, outside the payments it weights. Given the path before the step, w_before − w_before p = w_before (1 − p): R times the probability of the knocked-out side.
- R is evaluated at the front of the date, before its other statements, so it reads the dates before (an autocall's missed coupons).
- R cannot read the date's `spot()`, `fwd()` or a model quantity: those are the conditioned step's.
- A knock-out with a rebate is the only knock-out of its date: a corridor's two sides would each need their own probability.
- As the threshold (`knock_outs_as_thresholds`, or a level not known today), the same two statements pay R where the threshold sets the weight to 0: the hard script on the same draws. Under `fuzzy`, the rebate is smoothed with the threshold.
- The statements are ordinary ones, so the interpreter, the tape, the IR and the compiled kernels need nothing new.

Tests:
- `tests/testKnockOut.cpp`:
  - the writer's fixed point and the refusals;
  - one date against the closed form;
  - a quarterly phoenix with memory against the hard script, with a smaller error, under Black-Scholes and local vol;
  - as the threshold, the hard script to 1e-10;
  - the adjoint delta of an autocall with its last date in closed form against the bump, with no smoothing.
- `ScriptIrKnockOut` (the IR's engine on the CPU against the tape) and `GpuScriptsTest.KnockOutsGiveTheCpuNumbers`: an autocall with rebates.
- `api/app/assistant/prompt.py`: an autocall example, checked against the parser.

**L2: a level on a fixing still to come** (2026-12-03). The library's s0 is struck on 2027-01-04, after today, so `autocall * s0` was not known today, and every knock-out fell back to its threshold (§26.4, L2). A level may now be a number times one such fixing.
- **What counts as such a fixing:** a variable set once, at the top of a future date strictly before the knock-out, to `spot()`.
- **The resolution.** `LevelFolder` folds the level to a factor and the fixing's event and variable (`NodeStepQuantity::level_ref`, `level_ref_var`, then `StepMonitor::ref`, `ref_var`). `KnownToday` applies the same rules before indexing. A product of two fixings, a sum with one, or a division by one stays a threshold.
- **The CPU models** (Black-Scholes, local vol, Heston, SLV) read ln S_ref off their own path, the earlier event's spot (`mc::knock_out_log_refs`). `condition_on_survival` takes ln factor + ln S_ref as the side's log level. The fixing is a number of the path, so the adjoint carries the barrier's move with the spot.
- **The levels of one side at one date** are all numbers, or all factors of the same fixing (`knock_out_corridor`); otherwise the tightest level would depend on the path.
- **The IR** reads the fixing's variable from the path's state. The step row has two more columns, the side's flag, and the level is `select(rel, ln factor + Log(fixing), ln factor)`, with the fixing read as 1 where unused, so it stays finite. One such fixing per script, otherwise `path_program_unsupported`.
- **Bits:** CPU and IR compute the log level with the same operations, so they agree to the bit.

Tests:
- `tests/testKnockOut.cpp`:
  - a forward-start up-and-out (strike and barrier on next month's close) conditioned, against the hard script under Black-Scholes, local vol and Heston, with a smaller error;
  - its adjoint delta against the bump;
  - a phoenix struck next month against the hard script;
  - the forms that stay thresholds (a sum, two fixings, the date's own spot, a variable set later).
- `ScriptIrKnockOut` (the IR's engine against the tape, four models) and `GpuScriptsTest.KnockOutsGiveTheCpuNumbers`: a corridor and a rebate on a fixing still to come.

**L3: the library's phoenix** (2026-12-03). `api/app/product_library/phoenix-autocall.qms`:
- each early redemption is `knockOutAbove(autocall * s0, notional * (1 + coupon * (miss + 1)))`, and the `alive` flag is gone;
- the coupon stays a comparison, paid on the surviving weight;
- the last date is in closed form: `lastStepDigital` at the coupon barrier and at the protection, and the knock-in's share below the protection as E[S 1{S < K}] = K (1 − P(S > K)) − `lastStepPut(K)`.

Its greeks have a new mode, `# greeks: knock-out-separate` (`product_templates.GREEKS_MODES`, `pricing_service._knock_out_library`):
- the price comes from the conditioned run with no smoothing;
- the greeks come from a second run with the comparisons (the coupon) smoothed at the product's eps, 1, and the knock-outs still conditioned;
- under Heston and SLV (Feller) and rough Bergomi and Hull-White (no conditioning), that second run takes the knock-outs and the last step as their smoothed thresholds, as the `knock-out` mode does. For that, `smoothed_last_step` now also writes `lastStepCall` / `lastStepPut` as their payoff on the smoothed threshold, (K − S) smooth(K − S, eps).

The eps of 1 is the one measured for the hard script. It now smooths only the coupon barrier, so its price bias can only be smaller.

**Measured** (the Price page's route, `price_scripted_product`, SPY on 2026-11-25, eSSVI, `chain_iv`, 200,000 paths, Philox, greeks by AAD; the hard script is the one before L3):

| Model | Writing | Price | Delta |
|---|---|---|---|
| SLV (`auto`) | hard | 1010.566 ± 0.211 | 0.072 ± 0.054 |
| SLV (`auto`) | knock-out | 1010.534 ± 0.206 | 0.069 ± 0.021 |
| local vol (multilevel QMC, 0.2 % target) | hard | 996.419 ± 0.441 | 0.33 ± 0.47 |
| local vol (multilevel QMC, 0.2 % target) | knock-out | 996.646 ± 0.398 | 0.66 ± 0.072 |
| Black-Scholes | hard | 1034.506 ± 0.021 | 0.0266 ± 0.0396 |
| Black-Scholes | knock-out | 1034.512 ± 0.005 | 0.0178 ± 0.0003 |
| Heston | hard | 1009.653 ± 0.259 | 0.064 ± 0.064 |
| Heston | knock-out | 1009.663 ± 0.244 | 0.094 ± 0.014 |

What it says:
- The prices agree within their errors.
- The delta's error falls 2.5 to 130 times. Under local vol it falls from larger than the delta itself to a tenth of it.
- The price's error falls 4 times under Black-Scholes.
- Under SLV and Heston, whose price runs are dominated by the variance's own noise, the price's error barely falls.
- Local vol is priced to its 0.2 % target, so its error is the target's. Its remaining bias falls from 0.32 to 0.22.
- Time, warm: the same, 0.4 s for both under local vol. The first call of each script compiles its kernel (NVRTC).

**Spot controls are off under a conditioned knock-out.** `GenericVarianceReduction.AutocallUnderLocalVol`, which prices the library's phoenix, found it: with the spot controls (WP 19 §2.5) the price came out 50 to 70 high, more than 15 errors.
- The conditioned step draws the path on the surviving side, so the path's spots no longer have the model's mean, and the controls' known means are wrong.
- The library's barriers had the same bias since #369 when `control_variate` was ticked (off by default).
- `mc::choose_spot_controls` now takes the product's defline, and returns no control when a monitor is a knock-out, with the reason in the diagnostics. This is on the CPU and the GPU route.
- A knock-out priced as its threshold keeps its controls.
- The stratified terminal value stays unbiased (increment-wise transforms of iid normals) and still divides the phoenix's variance by 3.6.

Tests (`api/tests/test_knock_out_api.py`, `test_last_step_digital_greeks.py`, `tests/testVarianceReduction.cpp`):
- the template's knock-out and its mode;
- the phoenix's controls refused with their reason, its stratified run unbiased;
- under Black-Scholes and local vol, the price against the hard script, with a smaller error, and the greeks with only the coupon smoothed;
- under Heston, the greeks on the smoothed thresholds;
- the rewrite of `lastStepCall` / `lastStepPut`.

`methods.gen.json` (the Products page's measured "How it is implemented") still holds the hard script's run. `bench_products.py` reads today's market, and SPY's 2026-12-02 surface could not be built (see the PR). The panel's text for the `knock-out` modes is written (`web/src/shared/products/implementation.ts`), to be re-measured with `scripts/bench_products.py phoenix-autocall`.

**Left:**
- **L4: the coupon by Russian roulette in the greeks' run only.** Branch "paid" or "missed" with a fixed probability q, the step conditioned into the branch, weight p_branch / q. This removes the last smoothing, at the cost of the roulette's noise. Measure it against bump-and-reprice.

## 27. The adjoint's fold on the card: no host time between the launches (#361, 2026-11-24)

**What §25 found.** At 1M paths on the page's SLV grid, about 220 ms of a 550 ms call went between the adjoint's launches. Each launch:
1. ran `fold_trails` and `fold_batches`;
2. copied **every batch's dense row** to the host, synchronously: 8 batches a logical block × 12,908 risks, about 400 MB for the call;
3. folded those rows into the slices' sums on one host thread: the batch mean shifted by the slice's first, Σ n y, Σ n² y and Σ n² y², for the risks' errors.

The 64 MB host staging buffer also cut the call into small launches.

**The change.** `fold_slices` (`src/gpu/script.cu`) runs that fold on the card, one thread a parameter. Each thread walks the launch's batches in the host's order, with the host's operations written without contraction (`__ddiv_rn`, `__dmul_rn`, `__dadd_rn`), so **every risk keeps its bits**. The host still computes, per batch, what does not depend on the parameter: its slice, its units, and whether it opens its slice. It uploads those (a few bytes a batch) and copies the slices' sums back once at the end. The staging cap is gone: a launch is sized by the card's memory alone (`draw_setup`).

**Numbers.** `qm_gpu_risk_bench`, base and new binaries alternated three times, one V100, ms:

| Case | 65,536 paths | 1M paths |
|---|---|---|
| phoenix autocall, SLV page grid | 38.2 → **21.5** | 566 → **316** |
| digital call, SLV page grid | 30.7 → **14.3** | 387–748 → **252** |
| phoenix autocall, local-vol page grid | 46.7 → **36.8** | 1,200 → **908** |
| European call, local vol 30 × 12 (368 risks) | 21.1 → 20.9 | |

Every case gives the same bits, on the risk vectors' 17 digits. The call is now bound by the card: at 1M paths the adjoint kernel and its first two folds take about 330 ms.

**Next on the adjoint (§25):** the draws the backward sweep recomputes (Philox and Φ⁻¹, about a third of the kernel).

## 28. The multilevel run's level budget, resolved bias test and deadline (#383, 2026-11-26)

**What happened.** On SPY's chain of 2026-11-25, `one-touch` under local vol at the default target (0.2 % of the price) ran for tens of minutes after its route had answered 408:
1. The bias test read one estimate per level, each with an error about as large as the test's threshold (the variance step leaves sum V_l up to eps² / 2). On the eSSVI surface the run escalated level after level; on the SVI surface it stopped at level 2 by luck.
2. alpha, regressed without weights over levels known to 7 % and to 40 %, fell to its floor of 0.5, where the remaining bias is |Y_L| / (√2 − 1), 2.4 |Y_L|.
3. At level 6 the GPU needed 22,784 draws a path, more than the 21,201 Sobol dimensions. The exception threw the whole GPU run away; `device = "auto"` started again on the CPU, whose QMC met the same cap, then pseudo-random MLMC up to level 10.

The trace of the eSSVI run (Y_l ± its standard error, one V100 pair):

| Level | 1 | 2 | 3 | 4 | 5 |
|---|---|---|---|---|---|
| before | −0.074 ± 0.017 | −0.036 ± 0.013 | −0.036 ± 0.015 | −0.021 ± 0.011 | −0.018 ± 0.014 |
| after | −0.062 ± 0.011 | −0.032 ± 0.009 | −0.016 ± 0.012 | −0.008 ± 0.004 | |

**The changes** (`engines/mc/mlqmc.hpp`, `engines/mc/mlmc.hpp`):
- **Level budget.** A level beyond the device's Sobol dimensions throws `LevelBeyondCapacity`. Past the first levels, the run stops at the finest level it could build (`MlmcStop::DeviceCapacity`), with its price, its bias and a warning, instead of failing over to another device. On the first levels it still throws, for the caller's fallback.
- **The bias test decided on a resolved estimate.** The estimate now carries its standard error, that of the level it is read from, scaled alike (`MlmcResult::bias_std_error`, returned as `discretisation_bias_std_error`). While it is within two of those errors of the threshold, that level doubles its points, down to a quarter of the threshold (`kBiasResolution`).
- **alpha weighted, and bounded by the weak order.** The regression of log2 |Y_l| on l weights each resolved level by the inverse variance of log2 |Y_l|, (Y_l ln 2 / s_l)². alpha is clamped to [0.5, 1]: 1 is the weak order of Euler and Milstein, and a faster decay can only be noise (alpha = 1.18 from levels 1 and 2 passed the test at level 2 while later levels still corrected). The CPU's pseudo-random MLMC uses the same estimate.
- **Deadline.** `price_script(time_limit=…)`, which the API sets from `cancellation.engine_time_limit()` (what is left of the route's timeout): the MLQMC and MLMC loops stop there (`MlmcStop::TimeLimit`). A level being refined finishes first: on the CPU, 21.0 s for a 20 s limit.
- **What the user reads.** A run that stops short of its target adds the warning `discretisation_bias_target`, with the remaining bias ± its error against the target.

**Numbers** (the API's exact arguments, SPY 2026-11-25, `device = "auto"`, two V100s):

| | Before | After |
|---|---|---|
| eSSVI one-touch | > 4 min (level 6 throws, CPU fallback) | **6.8 s**, levels 0..4, 21.918 ± 0.024, bias 0.011 ± 0.004 |
| SVI one-touch | 4.6 s, levels 0..2, bias 0.031 | **0.8 s**, levels 0..2, 23.170 ± 0.030, bias 0.031 ± 0.008 |
| eSSVI one-touch, CPU, 20 s limit | not bounded | 21.0 s, stopped at its limit, bias 0.104 ± 0.029, warned |

The plain runs on one million paths (#383) put the eSSVI one-touch at 21.933 with 2,016 steps a year, so 21.918 sits within the target. The SVI run passes its test just under the threshold (0.031 for 0.033). The plain runs suggest its corrections do not yet halve between 504 and 2,016 steps a year (0.026, then 0.027), so its true remaining bias may be nearer 0.05. A window of three levels cannot see that; only more levels would.

Tests:
- `Mlmc.AnUnluckyOrLuckyCorrectionNeitherEscalatesNorStopsTheRun`: corrections one of their standard errors off at any number of points, either way, still stop at the right level.
- `Mlmc.TheRunStopsAtTheFinestLevelTheDeviceRuns`, `Mlmc.TheRunStopsAtItsDeadline` (MLQMC and CPU MLMC), `Mlmc.AlphaIsAtMostTheSchemesWeakOrder`, `Mlmc.ATimeLimitReachesTheScriptsMultilevelRoute`.
- `api/tests/test_mlmc_time_limit.py`: the library's one-touch on a skewed surface stops at its time limit and says so; the route hands the engine the time it has left.

## 29. The CPU PCG32 script route's slowdown since 2026-11-20 (#451, 2026-12-15)

perf_matrix of 2026-12-05 had the CPU PCG32 script route 1.32 times slower
on the vanilla call and 1.19 times on the local-vol lookback than on
2026-11-20. Re-measured on 2026-12-15 with the Python module of each commit
built the same way (Release, CPU), timed at the matrix's path counts on one
pinned core, interleaved, the minimum of several runs (the server was loaded:
the same build gives 0.156 s or 0.286 s from one run to the next, so a median
of three, as perf_matrix keeps, can move by that much):

| Route | 8526fd5 (2026-11-20) | f7c4b6c (2026-12-05) | abe3d2e9 (main, 2026-12-15) |
|---|---|---|---|
| Vanilla call, 2,302,248 paths | 0.153-0.157 s | 0.153-0.163 s | 0.154-0.158 s |
| Local-vol lookback, 708,562 paths | 3.68-3.90 s | 4.13-4.38 s | 4.70-4.87 s |

The prices are the same bits on all three. The vanilla has no regression:
the 1.32 of the issue was the machine. The local-vol lookback has one, and it
grew: +12 % at f7c4b6c, +25 % on main.

A first-parent bisection (lookback timed against the older build, interleaved,
bad above +6 %) puts the two steps at the merges of #364 (MLMC coarse-path
conditioning, ratio 1.21) and #476 (WP 33's PDE lots, +11 % over f7c4b6c).
Neither changes what a plain local-vol path computes: #476 touches no file of
the path, and on main the code #364 added to `LocalVolSimModel::generate_path`
(the conditioning branches) can be compiled out without any change in time.
They move GCC's inlining of the per-step lookup: on main
`local_vol_bilinear`, `GridView::strike_hermite` and `bracket` are calls of
their own (a py-spy native profile of the lookback: `strike_hermite` 27 % of
the samples, `generate_path` 16 %, `bracket` 10.5 %, `local_vol_bilinear`
10 %). Out of line, `strike_hermite` computes, every step, the weights'
derivatives in the spot that the lookup never reads, and the four divisions
of the node slopes; no search starts from the path's last cell. Forcing the
lookup inline (`always_inline` on `local_vol_bilinear` and `strike_hermite`)
was slower still (4.14-4.19 s): the fix is to drop the wasted work, not to
fight the inliner. Three changes, each the same bits (every number the
local-vol script route returns, price, standard error, AAD greeks, bias
estimate, Milstein and knock-out variants, PCG32 and Sobol, compared as
hexadecimal floats):

| Change | Lookback, 708,562 paths |
|---|---|
| main | 4.81-4.86 s |
| the CPU model reads the node slopes from a table (`GridView::slope`, as the GPU does since #419) | 4.44-4.59 s |
| `local_vol_bilinear` asks `strike_hermite` for no derivative weights (`dw` null) | 4.27-4.28 s |
| the step's searches start from the path's last cell (`GridHint`, as the GPU since §25) | 4.00-4.15 s |
| 8526fd5, for reference | 3.88-3.95 s |

What is left (about 3 %) is within what the inliner moves from one merge to
the next. Nothing was traded for it: no approximation, the same bits.

## 30. The page's displayed error against the spread across seeds (#689, 2026-12-17)

Batch 14 saw, on 16 seeds, the spread of the Price page's prices about 1.25
times the error it displays under SLV and 1.1 times under Heston and local
vol. Measured again on 64 to 640 seeds, the displayed error is right: what
16 seeds showed was the ratio's own noise (about ±18 % at 16 seeds), and the
products' AAD prices were then the smoothed run's, which #676 has since
replaced by the unsmoothed one.

**Set-up.** `pricing_service.price_scripted_product` on the Price page's
request bodies (`page_requests.json`, 50,000 paths) through the qmharness
production adapter (AgenticEnv #134), on its flat market: spot 100, r 3 %,
q 1 %, flat 20 % local vol; Heston v0 = theta = 0.04, kappa 1.5, xi 0.8,
rho -0.7; SLV on leverage 1. GPU, seeds 1..n, plain (`greeks_method="none"`)
and AAD requests separately. Ratio = sd of the n prices / rms of the n
displayed errors (sd / mean of the errors is 1-2 % higher: the mean of a
16-replicate error is c4(16) = 0.983 of its rms); coverage = share of
|price - mean of the n prices| < 1.96 x the displayed error.

**What to expect.** Every route's error is an estimate from replicates: 16
Sobol replicates on the plain route (Heston and SLV price there, with the
steps halved), 32 a level under local vol's multilevel QMC. A price over its
own 16-replicate error is a Student t with 15 degrees of freedom, so ±1.96
covers 93.1 % of the runs (t with 31: 94.1 %), and the standardised errors'
spread is sqrt(15/13) = 1.074, not 1.

| Model | Seeds x products | Ratio (95 % CI, chi-square) | Coverage ±1.96 (binomial 95 % CI) | sd of z |
|---|---|---|---|---|
| Black-Scholes | 64 x 6 | 0.963 [0.899, 1.037] | 93.8 % [90.8, 96.0] | 1.051 |
| local vol (multilevel QMC) | 64 x 6 | 1.013 [0.946, 1.091] | 93.5 % [90.5, 95.7] | 1.037 |
| Heston | 256 x 6 | 0.984 [0.950, 1.020] | 93.2 % [91.8, 94.4] | 1.065 |
| SLV | 256 x 6 | 0.996 [0.962, 1.032] | 93.4 % [92.0, 94.6] | 1.072 |

Products: European call (control), barrier reverse convertible, bonus
certificate, corridor variance swap, ladder call, reverse convertible. On
the first 64 seeds the AAD requests give each model's ratio within 0.01 of
the plain ones (most prices are the plain run's since #676; the corridor
variance swap and the reverse convertible price their smoothed run, 0.91-1.17
and 0.84-1.11 cell by cell).

The one cell whose interval left 1 on 64 seeds, the accumulator under local
vol (1.26 [1.08, 1.53], coverage 88 %), went to 1.041 [0.99, 1.10], coverage
93.4 %, on 640 seeds. The multilevel run's stopping rule does select its
error a little: it stops at the first point count whose estimated variance is
under the target, so a run that stops early on a low estimate shows too small
an error (the 16 runs of 640 that stopped at 4,096 points showed 0.063 for an
actual 0.079). A Gaussian model of the rule (32 replicates, the variance
halving at each doubling) puts the effect at 3-5 % on the ratio, coverage
93.4-93.9 %; deciding on half the replicates and reporting the other half's
error removes it (ratio 1.00) but covers 93.1 % (15 degrees of freedom): not
worth a change of the displayed number. Nothing was changed.

## 31. Unbiased greeks by a boundary correction instead of smoothing widths (#656, 2026-12-17)

**Status: studied, not adopted** (decision for the maintainer below). Nothing of the production estimators changed; the bench `qm_boundary_correction_bench` (`benchmarks/boundary_correction.cpp`, CPU) stays to measure it again.

**The question.** The discontinuous products get their AAD greeks either from a conditioned writing (`lastStepDigital`, `knockOutAbove`: §26.4, §26.6, WP 27 §14.18) or, where that is not possible, from an indicator smoothed over ± eps s0 (`# eps:`, §5's table). The widths leave a bias of order eps and must be tuned per product and per greek (§5, #642). Lakshtanov 2026 claims unbiased greeks with no width at all. Does it beat the widths, and the conditioned writings, at equal cost?

**The estimator** (Lakshtanov 2026, *Unbiased Monte Carlo Greeks for Discontinuous Payoffs*, arXiv 2609.06137, Theorems 1-2, §3-4, in kbase). V(θ) = E[F(Z, θ)], Z ~ N(0, I_d), F piecewise smooth with jumps on the surfaces g_i(Z, θ) = 0. For each indicator i:
- a fixed unit direction v_i = ∇_Z g_i(0) / |∇_Z g_i(0)| (one reverse pass at Z = 0, once);
- per path, u = v_i · Z and w = Z − u v_i (independent, since v_i is fixed and unit); the root u_i* of g_i(w + u v_i) = 0 by Newton;
- ∂V/∂θ = E[∂F/∂θ] (ordinary pathwise AAD, the jump ignored) + Σ_i E[ΔF_i φ(u_i*) ∂_θ g_i / ∂_u g_i at Z_i* = w + u_i* v_i], with ΔF_i = F(Z_i* + ε v_i) − F(Z_i* − ε v_i) from two forward replays of the whole path;
- an indicator is skipped when |g_i| / |∇g_i| > σ_skip = 20 (§3).

The proof is the Leibniz rule on the one-dimensional integral along v_i: the boundary term is φ(u*) times the root's speed −∂_θ g / ∂_u g. It holds at every crossing of the line, with the signed ∂_u g; the paper's statement assumes one crossing with ∂_u g > 0 (transversality, ∇_Z g ≠ 0 on the surface).

Fries 2018 (*Stochastic AD of discontinuous functions*, arXiv 1811.05741, §2-3) writes the same jump term as E[A ∂X/∂θ | X = 0] φ_X(0) and estimates it across paths: the δ becomes 1{|X| < w} / E[1{|X| < w}] times a density φ_X(0) fitted by regression over the paths. A width w remains (the regression's bias, his Tables 1-3), and it needs every path's X before any path's adjoint: a second pass, which our per-path adjoints (CPU tape, GPU per-path adjoint) do not have. Not prototyped.

**On paper, against what we have.**
- `lastStepDigital` and the Glasserman-Staum knock-out (§26.4) *are* this correction with v = e_k, the step's own normal, done in closed form: the conditional expectation over the last coordinate. Their boundary weight is φ / ∂_{z_k} g = φ / (σ √dt) (1 / (L √v √dt) under Heston), the failure #372 and §26.4 withhold the greeks for. Lakshtanov's v spreads over every normal up to the date, so the weight is φ / (σ √t_i): for a European digital under Black-Scholes the correction *is* the closed-form delta, path by path.
- The conditioned writings cost one Φ and one Φ⁻¹ a date and remove the jump from the payoff, so they also lower the price's variance (§26.4); the correction leaves the price as it is and costs, per path and per indicator not screened, a Newton (each step a forward-mode replay to the date) and two full replays: O(K n) model steps a path for K indicators on n steps, against O(n).
- Signed parts (#380, §26.4 L2b) exist because the conditioned paths cannot pay where the barrier is touched; the correction needs no such split (it differentiates the hard knock-in as written). The `# eps:` widths serve what conditioning cannot: comparisons that are not knock-outs (the phoenix's coupon), multi-asset triggers, and Heston / SLV below Feller.

**The bench.** `qm_boundary_correction_bench 65536 16` with `QM_BENCH_CORR_DIV=4` (the corrections on 262,144 paths, the root scan on 65,536). The three library products with fixed levels (started on a past fixing of 100: the site's delta), daily steps, r = 3 %, q = 1 %, σ = 20 %:
- Black-Scholes (exact steps);
- Heston v0 = θ = σ², κ 1.5, ξ 0.8, ρ −0.7: **Feller broken** (0.19), as SPY's, the model where the widths actually run; log-Euler with full truncation;
- the same with ξ 0.3: Feller holds (1.33).

Products: digital call (100 if S_T > 100, 1 year), up-and-out call (K 100, B 130, every close, 252 indicators), phoenix autocall (8 indicators, 2 years, 504 steps). Estimators on the same draws: the hard pathwise derivative; every indicator a ramp of half-width 0.1 to 3 % (what the site runs under Heston / SLV); the conditioned writing (production under Black-Scholes and local vol; for the phoenix the knock-out conditioned and the coupon smoothed at 1 %, `knock-out-separate`); the correction with Newton (the paper's algorithm); under Heston the correction with every root (a scan of [−8, 8] on a 0.5 grid, each sign change refined, signed ∂_u g). Pseudo-random draws (mt19937_64). The pathwise greeks run in forward-mode duals (`utils/dual.hpp`); the tape check (CPU tape against duals, 50 paths) agrees to 4e-12. References: the Black-Scholes digital in closed form; the others a central difference of the conditioned price (hard coupon) on common draws, spot ± 1 %, σ ± 0.5 point, 2^22 to 2^25 paths (their error printed: 0.05 to 0.9 %). Vega is ∂/∂σ (Heston: √v0 = √θ moved together).

What each column means (the metric of `qm_gpu_fuzzy_eps_bench`): the bias in % of the reference, ± its error (the run's and the reference's); se, the standard error of one 2^16-path run in %; µs a path on one thread, given the draws (5.6 to 28 µs a path, the same for all, not counted). **W** compares the work to a given noise with the production estimator's: (se_prod² µs_prod) / (se² µs), above 1 when the estimator reaches the same standard error in less time; shown only where the bias is within twice its error (or under 1 %). Bold: a bias beyond twice its error and above 1 %.

**bs, digital** (252 steps, 252 dims, 1 indicators).

Reference: delta 1.935759 +- 0.000000 (0.000 %), vega -38.7152 +- 0.0000 (0.000 %)

| estimator | delta bias % | delta se % | vega bias % | vega se % | us/path | delta W vs prod | vega W vs prod |
|---|---|---|---|---|---|---|---|
| hard pathwise | **-100.00 ± 0.00** | 0.00 | **+100.00 ± 0.00** | 0.00 | 3.0 | - | - |
| eps 0.1 % | -0.79 ± 1.54 | 6.15 | +0.83 ± 1.54 | 6.15 | 3.1 | 0.049 | 0.049 |
| eps 0.3 % | -1.28 ± 0.88 | 3.53 | +1.35 ± 0.88 | 3.53 | 3.1 | 0.15 | 0.15 |
| eps 1.0 % | +0.30 ± 0.48 | 1.92 | -0.29 ± 0.48 | 1.94 | 3.1 | 0.5 | 0.49 |
| eps 3.0 % | -0.50 ± 0.26 | 1.06 | +0.04 ± 0.29 | 1.16 | 3.1 | 1.6 | 1.4 |
| conditioned (production) | +0.04 ± 0.31 | 1.25 | -0.04 ± 0.31 | 1.25 | 3.6 | 1 | 1 |
| corr Newton | -0.00 ± 0.00 | 0.00 | +0.00 ± 0.00 | 0.00 | 11.9 | exact | exact |

**bs, upout** (252 steps, 252 dims, 252 indicators).

Reference: delta 0.066172 +- 0.000247 (0.373 %), vega -21.7578 +- 0.0262 (0.121 %)

| estimator | delta bias % | delta se % | vega bias % | vega se % | us/path | delta W vs prod | vega W vs prod |
|---|---|---|---|---|---|---|---|
| hard pathwise | **+428.31 ± 0.83** | 2.98 | **+149.41 ± 0.17** | 0.48 | 4.0 | - | - |
| eps 0.1 % | +9.98 ± 9.39 | 37.52 | +3.36 ± 3.25 | 12.99 | 7.6 | 0.13 | 0.1 |
| eps 0.3 % | -2.66 ± 5.64 | 22.49 | -0.75 ± 1.94 | 7.73 | 7.6 | 0.36 | 0.3 |
| eps 1.0 % | -4.75 ± 3.40 | 13.51 | +0.61 ± 1.14 | 4.52 | 7.6 | 0.99 | 0.87 |
| eps 3.0 % | **-24.49 ± 2.38** | 9.39 | **+5.18 ± 0.73** | 2.89 | 7.6 | - | - |
| conditioned (production) | -1.19 ± 1.62 | 6.30 | -0.46 ± 0.51 | 1.97 | 34.6 | 1 | 1 |
| corr Newton | +2.42 ± 1.78 | 3.48 | +0.69 ± 0.40 | 0.76 | 1863.3 | 0.061 | 0.12 |

**bs, phoenix** (504 steps, 504 dims, 8 indicators).

Reference: delta -0.504303 +- 0.002053 (0.407 %), vega -395.9687 +- 0.4371 (0.110 %)

| estimator | delta bias % | delta se % | vega bias % | vega se % | us/path | delta W vs prod | vega W vs prod |
|---|---|---|---|---|---|---|---|
| hard pathwise | **+131.58 ± 0.44** | 0.69 | **+85.97 ± 0.13** | 0.30 | 9.4 | - | - |
| eps 0.1 % | +1.92 ± 9.33 | 37.29 | +0.48 ± 2.37 | 9.45 | 9.6 | 0.051 | 0.063 |
| eps 0.3 % | +4.80 ± 5.51 | 21.98 | -0.86 ± 1.39 | 5.54 | 9.7 | 0.15 | 0.18 |
| eps 1.0 % | +2.11 ± 3.10 | 12.30 | -0.48 ± 0.79 | 3.11 | 9.7 | 0.46 | 0.58 |
| eps 3.0 % | +2.26 ± 1.91 | 7.46 | **+1.37 ± 0.49** | 1.90 | 9.7 | 1.3 | - |
| conditioned (production) | -1.70 ± 2.42 | 9.55 | +0.30 ± 0.68 | 2.69 | 7.5 | 1 | 1 |
| corr Newton | -0.53 ± 1.05 | 1.93 | -0.22 ± 0.21 | 0.36 | 169.0 | 1.1 | 2.5 |

**heston, digital** (252 steps, 504 dims, 1 indicators).

Reference: delta 2.224398 +- 0.004106 (0.185 %), vega -89.6320 +- 0.8476 (0.946 %)

| estimator | delta bias % | delta se % | vega bias % | vega se % | us/path | delta W vs prod | vega W vs prod |
|---|---|---|---|---|---|---|---|
| hard pathwise | **-100.00 ± 0.18** | 0.00 | **+100.00 ± 0.95** | 0.00 | 8.1 | - | - |
| eps 0.1 % | -1.41 ± 1.44 | 5.72 | diverges | diverges | 8.1 | 0.029 | - |
| eps 0.3 % | -0.26 ± 0.85 | 3.30 | diverges | diverges | 8.1 | 0.089 | - |
| eps 1.0 % | -0.37 ± 0.48 | 1.78 | diverges | diverges | 8.1 | 0.3 | - |
| eps 3.0 % (production) | +0.81 ± 0.31 | 0.98 | diverges | diverges | 8.1 | 1 | - |
| conditioned | **-23.59 ± 0.60** | 2.29 | diverges | diverges | 8.5 | - | - |
| corr Newton | **-90.10 ± 0.19** | 0.13 | **+58.56 ± 1.32** | 1.84 | 42.6 | - | - |
| corr roots | **-73.60 ± 0.27** | 0.20 | **-444.15 ± 7.99** | 7.93 | 260.9 | - | - |

**heston, upout** (252 steps, 504 dims, 252 indicators).

Reference: delta 0.556815 +- 0.000272 (0.049 %), vega 15.4701 +- 0.0631 (0.408 %)

| estimator | delta bias % | delta se % | vega bias % | vega se % | us/path | delta W vs prod | vega W vs prod |
|---|---|---|---|---|---|---|---|
| hard pathwise | **+21.63 ± 0.10** | 0.36 | diverges | diverges | 9.4 | - | - |
| eps 0.1 % | -0.67 ± 0.97 | 3.88 | diverges | diverges | 12.8 | 0.21 | - |
| eps 0.3 % | -0.87 ± 0.65 | 2.61 | diverges | diverges | 12.8 | 0.46 | - |
| eps 1.0 % (production) | **-1.39 ± 0.44** | 1.76 | diverges | diverges | 12.8 | - | - |
| eps 3.0 % | **-7.41 ± 0.36** | 1.42 | diverges | diverges | 12.8 | - | - |
| conditioned | -33.90 ± 187.59 | 750.37 | diverges | diverges | 34.0 | 2.1e-06 | - |
| corr Newton | **+18.07 ± 0.20** | 0.39 | diverges | diverges | 3225.8 | - | - |
| corr roots | **+15.83 ± 0.41** | 0.40 | diverges | diverges | 19777.5 | - | - |

**heston, phoenix** (504 steps, 1008 dims, 8 indicators).

Reference: delta -0.827328 +- 0.002511 (0.304 %), vega -241.5526 +- 0.6428 (0.266 %)

| estimator | delta bias % | delta se % | vega bias % | vega se % | us/path | delta W vs prod | vega W vs prod |
|---|---|---|---|---|---|---|---|
| hard pathwise | **+119.44 ± 0.32** | 0.39 | diverges | diverges | 20.5 | - | - |
| eps 0.1 % | +7.26 ± 6.39 | 25.53 | diverges | diverges | 20.6 | 0.11 | - |
| eps 0.3 % | +4.00 ± 3.77 | 15.04 | diverges | diverges | 20.6 | 0.31 | - |
| eps 1.0 % (production) | -0.02 ± 2.10 | 8.31 | diverges | diverges | 20.7 | 1 | - |
| eps 3.0 % | -0.75 ± 1.29 | 5.00 | diverges | diverges | 20.7 | 2.8 | - |
| conditioned | +809.40 ± 14710.38 | diverges | diverges | diverges | 11.5 | 3.6e-08 | - |
| corr Newton | **+104.68 ± 0.64** | 1.12 | diverges | diverges | 428.6 | - | - |
| corr roots | **+87.69 ± 1.42** | 1.38 | diverges | diverges | 2903.8 | - | - |

**heston-feller, digital** (252 steps, 504 dims, 1 indicators).

Reference: delta 1.927406 +- 0.003094 (0.161 %), vega -71.2940 +- 0.1561 (0.219 %)

| estimator | delta bias % | delta se % | vega bias % | vega se % | us/path | delta W vs prod | vega W vs prod |
|---|---|---|---|---|---|---|---|
| hard pathwise | **-100.00 ± 0.16** | 0.00 | **+100.00 ± 0.22** | 0.00 | 10.0 | - | - |
| eps 0.1 % | -0.20 ± 1.55 | 6.18 | +0.42 ± 1.95 | 7.75 | 10.0 | 0.062 | 0.058 |
| eps 0.3 % | -0.17 ± 0.90 | 3.55 | +0.29 ± 1.14 | 4.45 | 10.0 | 0.19 | 0.18 |
| eps 1.0 % | -0.31 ± 0.51 | 1.92 | +0.46 ± 0.64 | 2.42 | 10.0 | 0.64 | 0.59 |
| eps 3.0 % | -0.68 ± 0.31 | 1.06 | **+1.62 ± 0.41** | 1.39 | 10.0 | 2.1 | - |
| conditioned (production) | -0.37 ± 0.40 | 1.47 | +0.05 ± 0.50 | 1.78 | 11.0 | 1 | 1 |
| corr Newton | +0.08 ± 0.17 | 0.09 | -0.22 ± 0.26 | 0.29 | 70.9 | 42 | 5.9 |
| corr roots | +0.11 ± 0.18 | 0.09 | -0.23 ± 0.37 | 0.29 | 203.9 | 14 | 2 |

**heston-feller, upout** (252 steps, 504 dims, 252 indicators).

Reference: delta 0.159214 +- 0.000385 (0.242 %), vega -31.6888 +- 0.0599 (0.189 %)

| estimator | delta bias % | delta se % | vega bias % | vega se % | us/path | delta W vs prod | vega W vs prod |
|---|---|---|---|---|---|---|---|
| hard pathwise | **+224.01 ± 0.41** | 1.34 | **+166.66 ± 0.25** | 0.64 | 9.0 | - | - |
| eps 0.1 % | +2.89 ± 4.80 | 19.17 | +3.49 ± 3.69 | 14.74 | 12.1 | 0.21 | 0.23 |
| eps 0.3 % | +1.62 ± 2.97 | 11.82 | +2.00 ± 2.31 | 9.19 | 12.1 | 0.55 | 0.6 |
| eps 1.0 % | **-6.92 ± 1.96** | 7.78 | -1.85 ± 1.51 | 5.99 | 12.2 | - | 1.4 |
| eps 3.0 % | **-32.42 ± 1.48** | 5.83 | **-6.38 ± 1.06** | 4.16 | 12.1 | - | - |
| conditioned (production) | +0.46 ± 1.25 | 4.91 | -0.09 ± 1.02 | 3.99 | 38.2 | 1 | 1 |
| corr Newton | +0.82 ± 0.89 | 1.71 | -0.06 ± 0.53 | 0.98 | 8627.8 | 0.036 | 0.073 |
| corr roots | +1.15 ± 1.73 | 1.71 | +0.13 ± 1.00 | 0.98 | 23274.5 | 0.014 | 0.027 |

**heston-feller, phoenix** (504 steps, 1008 dims, 8 indicators).

Reference: delta -0.251827 +- 0.002160 (0.858 %), vega -316.9008 +- 0.3752 (0.118 %)

| estimator | delta bias % | delta se % | vega bias % | vega se % | us/path | delta W vs prod | vega W vs prod |
|---|---|---|---|---|---|---|---|
| hard pathwise | **+183.58 ± 0.94** | 1.51 | **+77.12 ± 0.16** | 0.41 | 15.4 | - | - |
| eps 0.1 % | -34.85 ± 20.26 | 80.96 | +4.06 ± 2.59 | 10.36 | 15.6 | 0.046 | 0.057 |
| eps 0.3 % | -10.75 ± 12.02 | 47.96 | +2.73 ± 1.52 | 6.07 | 15.6 | 0.13 | 0.17 |
| eps 1.0 % | -0.78 ± 6.75 | 26.78 | +0.96 ± 0.87 | 3.45 | 15.6 | 0.42 | 0.51 |
| eps 3.0 % | +1.62 ± 4.14 | 16.20 | +0.52 ± 0.55 | 2.14 | 15.6 | 1.2 | 1.3 |
| conditioned (production) | +2.31 ± 5.31 | 20.97 | -0.16 ± 0.76 | 2.99 | 10.7 | 1 | 1 |
| corr Newton | -3.11 ± 2.92 | 5.57 | -0.01 ± 0.29 | 0.52 | 540.2 | 0.28 | 0.65 |
| corr roots | -5.12 ± 5.64 | 5.57 | +0.17 ± 0.54 | 0.52 | 1796.9 | 0.084 | 0.2 |

**What it says.**
1. **Where the widths actually run (Heston, Feller broken), the correction fails.** Its delta is off by −74 % (digital), +16 % (up-and-out), +88 % (phoenix) even with every root, while the widths the site uses are within 1.4 % (digital 3 %: +0.8 ± 0.3; up-and-out 1 %: −1.4 ± 0.4; phoenix 1 %: 0.0 ± 2.1). The reason, measured line by line (`QM_BENCH_DEBUG_LINES`): along v, g(u) = ln S_T − ln K is not a smooth monotone function. Pushing every spot normal up drains the variance (ρ < 0), full truncation holds it at 0, and ln S_T levels off near the drift's value, here within a few 0.01 of the boundary: lines cross it up to nine times at a 0.05 grid, with ∂_u g near 0 over whole intervals. Even the line integral's own derivative does not settle (its central difference moves from 4.0 to 12.6 when the bump falls from 0.5 % to 0.05 %). The paper's assumption ∇_Z g ≠ 0 on the surface fails on a set of positive probability: the zero-variance paths. That is the same degeneracy as the conditioned writings' 1/(L √v √dt) (their delta here: −24 % for `lastStepDigital`, a standard error of 750 % for the knock-out), seen from the whole path instead of the last step. No pathwise vega is usable there either: the smoothed and conditioned vegas diverge through √v at 0. So the correction cannot remove the `# eps:` headers, nor #642, under Heston / SLV below Feller.
2. **Where it works, it is unbiased and quieter, and the paper's numbers hold.** Black-Scholes and Heston with Feller holding: every correction bias is within twice its error (largest −3.1 ± 2.9 %, the phoenix above Feller), with 3 to 270 times less variance than the conditioned writing (the Black-Scholes digital: none at all) and 15 to 450 times less than the 1 % width.
3. **At equal cost it wins only with few indicators per path.**
   - Digital: exact under Black-Scholes (zero variance, the closed form); under Heston with Feller holding, 41 times less work than `lastStepDigital` for the delta, 6 times for the vega.
   - Phoenix (8 indicators): 1.1 (delta) and 2.5 (vega) times less work than `knock-out-separate` under Black-Scholes; under Heston with Feller holding it loses (3.6 and 1.5 times more work: 50 times the cost a path, Newton taking 5.5 Heston replays a root).
   - Up-and-out (252 indicators, 249 not screened at σ_skip 20: the root u* of a close is the same for every path under Black-Scholes, below 6 (φ above 6e-9) from the twelfth close on, so no screening can skip more than the first dozen): 54 times the conditioned writing's cost a path under Black-Scholes, 226 times under Heston, for 3 to 16 times less variance: 8 to 27 times more work for the same error.
4. **The production rows of §5 hold up.** Black-Scholes: the conditioned writings are unbiased (digital +0.04 ± 0.31, up-and-out −1.2 ± 1.6, phoenix −1.7 ± 2.4), and the phoenix coupon's 1 % smoothing leaves no visible bias. The 3 % width of the up-and-out is biased (−24 %) as §5's table says; 1 % is not, within its 3.4 %.

**Decision for the maintainer.** Recommendation: **do not replace the widths or the conditioned writings with the correction.** It does not work where the widths are needed (Heston / SLV below Feller: the zero-variance paths break it as they break conditioning), and where it works the conditioned writings are cheaper for daily barriers. Two narrow uses stay open, neither needed now:
- the digitals and last-step payoffs under local vol and Heston above Feller (41 times less work than `lastStepDigital` measured under Heston above Feller; not measured under local vol);
- the phoenix's coupon comparison under local vol, the one place a width runs under a model that conditions (2.5 times less work for the vega under Black-Scholes, 1.5 times more under Heston above Feller; the 1 % width shows no bias in either, so the gain would be variance only).

**What an implementation in the IR / GPU would cost** (if one of those is taken):
- *The IR*: every comparison and knock-out site at every date becomes an indicator with its g (the compared difference, already the fuzzy lowering's operand). Its direction v_i (length up to d, the date's normals) from one adjoint at Z = 0 on the host, K × d doubles (up-and-out 252 × 252, 0.5 MB; phoenix under Heston 8 × 1008).
- *The kernel*: per path and indicator not screened, a Newton of 2 to 7 forward-mode replays to the date (measured: 2 to 3 under Black-Scholes, 4 to 7 under Heston) in duals of one more direction than the greeks, then two full forward replays at Z* ± ε v. The replays need the path's normals again: regenerated from the Sobol index and the bridge, then shifted along v (the shift lives in the bridge's input space, so the bridge runs again too). Cost a path: (1 + Σ_i (N_Newton n_i / n + 2)) path evaluations; measured on the CPU 4 (digital), 18 (phoenix) and 460 (daily up-and-out) times the hard pathwise run under Black-Scholes. The screening varies by path, so warps diverge; the duals of 3 directions over a Heston step add registers.
- *Not covered*: under Heston / SLV below Feller it would need every root of a rough function along the line, with weights that are not bounded; none of the variants measured here is unbiased there.
- *QMC*: the correction's integrand along Sobol points was not measured (pseudo-random throughout); smoothing and conditioning gain from Sobol (§5's tables are Sobol), which would move the equal-cost ratios.

**What remains** (for #656): nothing, unless the maintainer takes one of the two narrow uses; local vol was not measured (it needs the surface's own direction, the same code with the local-vol step) and would be the first step of either.

## § #716. The tree evaluator's exercise() without a heap vector (2026-12-17)

After #692 the tree pilot (`ScriptedProduct::exercise_pilot_tree`, used when
the bytecode refuses a script or `ScriptSettings::bytecode` is off) still made
about 980 heap allocations a path on the daily American put:
`Evaluator::exercise()` built a `std::vector<double>` of regressors on every
call, and each observation the pilot recorded copied it into a vector of its
own.

Now `exercise()` fills a buffer the evaluator keeps (the arguments are
evaluated onto the value stack, then read off it in order: the same values,
cast the same way), and the pilot's observations are one flat log
(`Evaluator::ExerciseLog`: events, and regressors row after row), which the
pilot copies into `ExercisePilotPath::regressors` at once. The
`FuzzyEvaluator` and the tape evaluator (`Evaluator<Number>`) are the same
template and get it too. No arithmetic changed: the policy's decision reads
the same doubles (`ExercisePolicy::decide` on a pointer and a count).

`benchmarks/lsm_pilot.cpp` (`qm_lsm_pilot_bench`, release preset, one core of a
loaded server, load average ~45 on 56 cores, so the times are noisy: the
unchanged bytecode rows moved by up to 20 % between runs), 20 000 pilot paths,
six runs each:

| product, pilot | allocations / path before | after | pilot s before (min / median) | after (min / median) |
|---|---|---|---|---|
| American put, tree | 981.9 | 2.01 | 3.90 / 5.61 | 3.10 / 3.69 |
| American call, tree | 749.2 | 2.01 | 3.78 / 4.66 | 3.44 / 3.87 |
| American put, bytecode | 2.00 | 2.00 | 0.94 / 0.97 | 1.12 / 1.38 (unchanged code: noise) |

The two allocations left per path are the `ExercisePilotPath`'s own two
vectors, as on the bytecode. `qm_lsm_pilot_bench prices` (every early-exercise
script of the library, three models, bytecode and tree, seeds 1 to 3: price,
standard error and the fitted rule's hash at 17 digits) prints the same 114
lines before and after.

## § #374 lead 1. Numerical smoothing before QMC and multilevel (2026-12-17)

**Status: studied.** Adopted for two cases, each with its own issue (below); not adopted for the autocall under local vol. The issue's other leads: [WP 41](41-beyond-multilevel.md). Nothing in the production estimators changed (the precision rule, §3): the prototype `qm_numerical_smoothing_study` (`benchmarks/numerical_smoothing_study.cpp`, CPU) stays to measure it again.

**The method** (Bayer, Ben Hammouda & Tempone, `arxiv-2111.01874` §2.2 for QMC, `arxiv-2003.05708` §2-3 for MLMC; Glasserman 2003 §7.2.3 for smoothing by conditioning, `glasserman-monte-carlo-methods-financial-engineering`). Build the path by the Brownian bridge, whose first coordinate is y = W_T / √T (their eq. 2.6: W(t) = t y / √T + B(t)). Given the bridge's other coordinates, every date's spot is increasing in y, so each indicator of the payoff (a barrier, a trigger, a strike) has one root y*. The hard payoff is then integrated over y between the roots, and QMC or MLMC runs on the remaining coordinates:
- the roots by a safeguarded Newton on the path and its tangent in y (the paper's Newton, `TOL_Newton`);
- each piece between two roots by Gauss-Legendre in the Gaussian measure, u = N(y). The paper uses Laguerre on the semi-infinite pieces (its eq. 2.11, Remark 2.5); in u a constant piece is exact whatever the node count, which is what the autocall's coupons are, so a piece whose two Gauss nodes agree is taken as constant (two path evaluations instead of M).
- On both MLMC levels the same y and the same bridge: the fine and the coarse path each find their own roots (`arxiv-2003.05708` §3, eq. 3.1).

**Which direction.** The issue asked for "the last step's Brownian increment". That is `lastStepDigital` itself (WP 27 §14.17), and it fails as it does under Heston and SLV below Feller (WP 27 §14.18). The paper's direction is the global one, W_T, and that is the one measured. Under Heston the spot's Brownian motion is written ρ W_v + √(1 − ρ²) W_⊥ and the smoothing runs along W_⊥'s terminal coordinate. The variance path does not depend on it, so ln S_t is **affine** in y: ln S_t = A_t + c_t y, with c_t = √(1 − ρ²) Σ_{k ≤ t} √v_k⁺ Δt_k / √T. The roots and the integrals are then closed forms (Black-Scholes is the case v constant). This is why #656 (§31) failed under Heston and this does not: #656 smoothed along the direction of all the spot's normals, which pushes the variance too (ρ < 0), and ln S_T then levels off and crosses the boundary several times. Along W_⊥ the variance is held fixed, c_t > 0 unless v⁺ stayed at 0 over the whole of [0, t], and there is one root. The same holds for any model whose variance does not depend on W_⊥: Bates (its jumps are independent of W_⊥), rough Bergomi. SLV and local vol are not affine (the leverage, the local vol depend on S): they need the Newton route.

**The prototype.** The three estimators run on the same draws:
- *hard*: the library's scripts;
- *conditioned*: #369's knock-out (Glasserman & Staum's one-step survival) for the up-and-out, #370 L3 for the phoenix (the autocall a knock-out with its redemption as rebate, the coupon a comparison on the surviving weight, the last date in closed form), with the coarse path conditioned on the fine one (§26.1) and, under "Milstein before dates", the library's §26.5 step;
- *smoothed*: the method above.

The library's local-vol lookup (`mc::local_vol_bilinear`, `local_vol_with_slope`) on `qm_mlmc_conditional_bench`'s skewed 5 × 3 surface, its Brownian bridge and its Sobol sequence (digital shift, 32 replicates, as `MlqmcSettings`). Products: the up-and-out call K = 100, B = 130 on 252 daily closes, one year (level 0 daily); the phoenix on 100 (autocall 100, coupon 70 with memory, protection 60, two years, semi-annual; level 0 monthly); the digital K = 100 paying 100 in one year (level 0 daily). Heston: v0 = θ = 0.04, κ = 1.5, ξ = 0.8, ρ = −0.7, Feller ratio 0.19 (SPY's fits: 0.18), Euler with full truncation. Black-Scholes: σ = 0.2. Times are the prototype's on the CPU, 5 threads, on a loaded server: their ratios are what counts.

**Checked.** The prototype reproduces the library's numbers where they exist: the up-and-out's price 5.44 to 5.48 (§26.4: 5.4495 ± 0.018); its V_1 hard / conditioned 1.92 / 0.243 (§26.4: 2.37 / 0.31; the library's closes are business days, these are equal steps); β under Milstein before dates 0.99 hard, 1.49 conditioned (§26.5: 0.95, 1.47); the phoenix's multilevel cost conditioned against hard ÷2.4 (§26.6: ÷2.5); the MLQMC cost conditioned against hard ÷3.0 (§26.4 L4 on the GPU: ÷3.4 with the select). Each estimator is unbiased against hard on the same i.i.d. paths (`check`): the paired difference smoothed − hard is −0.0023 ± 0.017 (up-and-out, local vol, 200,000 paths), +0.05 ± 0.43 (phoenix, local vol), +0.13 ± 0.09 (phoenix, Heston, 10⁶ paths), −0.007 ± 0.008 (up-and-out, Heston).

**The smoothing's own error** (`bias`, local vol, level 0, 20,000 paths, against 64 nodes and a Newton tolerance of 1e-13). It is a bias of the finest level that no level corrects (`arxiv-2003.05708` eq. 3.4), so it is measured:

| Nodes per piece | up-and-out: error | path evaluations / path | phoenix: error | path evaluations / path |
|---|---|---|---|---|
| 2 | −3.7e-3 | 11.1 | +0.13 | 43.7 |
| 4 | −9.6e-5 | 13.1 | +0.018 | 61.7 |
| 8 | **+3.0e-6 ± 4.5e-7** | **17.1** | +2.8e-3 | 97.7 |
| 8, constant pieces on two nodes | | 19.1 | **+2.8e-3 ± 7e-5** | **66.6** |
| 16 | +2.6e-7 | 25.0 | +4.3e-4 | 169.7 |

- Relative to the price, 8 nodes leave 6e-7 (up-and-out) and 3e-6 (phoenix): four orders under the page's 0.2 % target. The phoenix converges slower because its piece below the protection pays 10 S_T, which in u has the end-point singularity of N⁻¹ at 0 (a Laguerre rule there would do better).
- The Newton tolerance does not matter: 1e-4 gives the same error as 1e-10 to every digit, for 14.9 instead of 17.1 path evaluations (up-and-out).
- **The cost of the root-finding and the quadrature**, in whole-path evaluations per path: 17 for the up-and-out (2 roots: about 8 Newton iterations with the tangent, 8 nodes, one starting path), 67 for the phoenix (8 roots, 9 pieces). The up-and-out's cost does not depend on its 252 dates: one barrier root (the root of max_d ln S_d − ln B) and one strike root. The phoenix pays for each of its 8 indicators. In time on the prototype: ×20 the hard path for the up-and-out, ×7 the conditioned one; ×69 and ×44 for the phoenix. Under Black-Scholes and Heston (affine) the cost is one path and the closed forms: ×1.05 the hard path (up-and-out).

**Multilevel Monte Carlo, local vol** (`mlmc`: i.i.d. draws, fixed levels, 100,000 paths a level for the up-and-out, 50,000 for the phoenix; β and α are least-squares slopes over the corrections; κ_L the kurtosis of the finest correction; cost = (Σ_l √(V_l C_l))² over the levels, C_l the measured time):

| Product, scheme | Estimator | V_0 | V_1 | V_L | β | κ_L | Cost |
|---|---|---|---|---|---|---|---|
| up-and-out, log-Euler, L = 4 | hard | 61.4 | 1.92 | 0.68 | 0.52 | 920 | 9.0e-3 |
| | conditioned (#369) | 53.7 | 0.243 | 0.084 | 0.52 | 286 | 6.9e-3 |
| | **smoothed** | **2.68** | **6.3e-3** | **7.9e-4** | **0.99** | **4.0** | **2.0e-3** |
| up-and-out, Milstein before dates, L = 4 | hard | 61.4 | 2.35 | 0.28 | 0.99 | 2157 | 1.0e-2 |
| | conditioned (#369) | 53.7 | 0.362 | 0.016 | 1.49 | 311 | 8.7e-3 |
| | **smoothed** | **2.68** | **9.4e-3** | **1.5e-4** | **2.00** | **4.1** | **2.6e-3** |
| phoenix, log-Euler, L = 6 | hard | 3.89e4 | 2923 | 465 | 0.54 | 563 | 2.33 |
| | conditioned (#370 L3) | 3.18e4 | 1017 | 139 | 0.58 | 199 | **0.98** |
| | smoothed | **919** | **107** | **4.1** | **0.94** | **5.0** | 3.14 |
| phoenix, Milstein before dates, L = 6 | hard | 3.78e4 | 1279 | 45.0 | 0.96 | 3473 | 1.00 |
| | conditioned (#370 L3) | 3.10e4 | 255 | 2.50 | 1.37 | 2034 | **0.42** |
| | smoothed | **861** | **25.1** | **0.037** | **1.89** | **8.9** | 0.92 |

What it says:
1. **The smoothing does what the paper proves**: β = 1 with log-Euler (Theorem 3.7: V_l = O(Δt_l), the rate of a Lipschitz payoff) and β = 2 with Milstein before the dates (Remark 3.10: the canonical complexity), against 0.5 and 1 for the hard payoff and 0.5 and 1.4 to 1.5 for the conditioned writings. The kurtosis stays at 4 to 9 at every level (Corollary 3.11), against hundreds to thousands, so the adaptive run's variance estimates are reliable.
2. **The corrections are 40 (V_1) to 100 times (V_4) quieter than #369's** on the up-and-out, and level 0's variance falls 20 times (61 → 2.7): the smoothing integrates the whole year's terminal direction, where #369 conditions one day at a time.
3. **At equal error the up-and-out gains 3 to 4 times over #369** with plain Monte Carlo (cost 2.0e-3 against 6.9e-3 and 9.0e-3 over levels 0..4), despite costing 20 times the hard path; most of its cost is level 0. The gain grows as the target tightens (β > γ = 1 against β = γ / 2): extrapolating each estimator's β and its cost growth to Giles' L(ε) (`equal_error.py` on the tables), log-Euler, the smoothed run costs 1.7 times less than hard at the page's 0.2 % target and 8 times less at 0.01 %, and 3 and 4 times less than #369.
4. **The phoenix does not gain.** Its 8 indicators make a path 67 evaluations, and its correction variances fall only 10 to 40 times against #370 L3's: the multilevel cost is 3.2 times (log-Euler) and 2.2 times (Milstein before dates) higher. β = 1.9 against 1.4 does not close the gap at any target worth having: extrapolated to ε = 0.002 % of the price (L = 9), the smoothed run still costs 2.1 times #370 L3's.

**Randomised QMC** (`rqmc`: 32 digitally shifted Sobol replicates through the Brownian bridge, as `MlqmcSettings`; the slope of Var[replicate mean] against N over 16 ≤ N ≤ 8,192 (up-and-out) or 16,384 (phoenix); "time × Var" at the largest N, the time at unit variance, smaller is better; the gains are the smoothed estimator's against hard / conditioned):

| Model, product, level | Slope: hard / conditioned / smoothed | Time × Var: hard / conditioned / smoothed | Gain |
|---|---|---|---|
| Black-Scholes, up-and-out, 0 | −1.15 / −1.15 / −1.36 | 9.7e-6 / 6.5e-5 / 1.8e-7 | ÷55 / ÷370 |
| local vol, up-and-out, 0 | −1.18 / −1.20 / −1.27 | 1.37e-4 / 1.47e-4 / 5.4e-5 | ÷2.5 / ÷2.7 |
| local vol, up-and-out, correction 2 | −1.16 / −1.04 / −1.09 | 1.44e-4 / 2.4e-5 / 3.3e-6 | ÷43 / ÷7.3 |
| Heston, up-and-out, 0 | −1.02 / −1.02 / −1.20 | 6.4e-5 / 4.1e-4 / 2.2e-5 | ÷3.0 / ÷19 |
| Black-Scholes, phoenix, 0 | −1.35 / −1.47 / **−2.01** | 9.8e-5 / 1.3e-4 / 1.3e-7 | ÷750 / ÷960 |
| local vol, phoenix, 0 | −1.28 / −1.40 / −1.46 | 2.9e-3 / 2.3e-3 / 1.4e-3 | ÷2.0 / ÷1.7 |
| local vol, phoenix, correction 3 | −1.13 / −1.07 / −1.10 | 2.3e-2 / 5.1e-3 / 1.5e-2 | ÷1.6 / ×2.9 |
| Heston, phoenix, 0 | −1.17 / −1.18 / −1.20 | 2.3e-3 / 3.1e-3 / 3.9e-3 | ×1.7 / ×1.2 |

- **The RQMC rate barely moves.** Only where the smoothed integrand is smooth in every remaining coordinate does Sobol reach its N⁻² (the phoenix under Black-Scholes: −2.01). Elsewhere it stays near −1.1 to −1.5: under local vol the barrier root is the minimum of 252 dates' roots, a kinked function of the other coordinates, and under Heston the variance path (half the dimensions, unsmoothed) dominates. The gains are constant factors from the variance, not a rate.
- **Under Heston the price gains little**: ÷3 on the up-and-out, nothing on the phoenix (its variance is the variance path's, §26.6 already saw it). Under Black-Scholes the smoothed estimator is the exact conditional expectation for the cost of one path, ÷55 to ÷750. (The conditioned writings look expensive under Black-Scholes and Heston here because the prototype's hard path there is the affine closed form; the library's GPU measured them ÷4.8 better than hard, §26.4 L4.)

**Multilevel QMC, local vol, the up-and-out** (`mlqmc`: levels 0..4 at 32 × 4,096 points; V_l = N Var[mean], cost = (Σ √(V_l C_l))², the §26.2 metric):

| Scheme | V_0: hard / conditioned / smoothed | V_4 | β (QMC) | Cost: hard / conditioned / smoothed |
|---|---|---|---|---|
| log-Euler | 6.19 / 4.13 / **0.131** | 0.61 / 0.093 / **3.7e-4** | 0.51 / 0.12 / **0.91** | 3.9e-3 / 1.29e-3 / **1.9e-4 (÷6.8 against #369)** |
| Milstein before dates | 6.19 / 4.13 / **0.131** | 0.34 / 0.018 / **6.2e-5** | 1.06 / 1.31 / **1.66** | 3.9e-3 / 1.17e-3 / **1.45e-4 (÷8.1)** |

With QMC the up-and-out's gain over #369 doubles (÷6.8 to ÷8.1, against ÷3.4 with plain Monte Carlo): level 0, which dominates the smoothed run, gains most from Sobol (its variance falls 32 times against #369's, 47 times against hard). At the page's 0.2 % target (Giles' L(ε) = 1) the smoothed run costs 4.8 times less than #369 (log-Euler) and 5.9 times less under Milstein before dates; at 0.01 %, 10 and 7.5 times less.

**Multilevel QMC, local vol, the phoenix** (levels 0..6, 32 × 4,096 points). Cost hard / #370 L3 / smoothed: log-Euler 1.05 / **0.25** / 0.36; Milstein before dates 0.22 / **0.039** / 0.057. Level 0 of the smoothed run is 107 times quieter than hard (N Var 9.4 against 999 for #370 L3 and 2,786 for hard), but its corrections only 3 to 50 times, at 40 to 110 times the cost. At the page's 0.2 % target (L = 1) the smoothed run is 1.4 times cheaper than #370 L3; from 0.05 % on (L ≥ 3) it is 1.4 to 1.6 times dearer.

**The digital** K = 100 paying 100 in a year (one indicator: the smoothed estimator is one Newton root and one constant piece, 9 path evaluations; its quadrature is exact, error 1e-14):

| | hard | conditioned (`lastStepDigital`, coarse conditioned) | smoothed |
|---|---|---|---|
| MLMC log-Euler, levels 0..4: V_1, β, κ_4, cost | 56.6, 0.54, 493, 0.160 | 9.07, 0.52, 224, 0.070 | **0.54, 1.00, 3.2, 6.0e-3 (÷12)** |
| MLMC Milstein before dates: β, cost | 1.18, 0.059 | 1.51, 0.039 | **2.00, 5.2e-4 (÷76)** |
| MLQMC log-Euler: N Var level 0 / 4, cost | 53.9 / 16.0, 0.069 | 11.7 / 4.6, 0.013 | **0.022 / 0.014, 5.3e-4 (÷25)** |
| RQMC level 0, local vol: slope, time × Var | −1.18, 5.2e-4 | −1.34, 1.3e-4 | **−1.68, 1.1e-6 (÷110)** |
| RQMC level 0, Heston: time × Var | 1.6e-3 | 1.5e-3 | 7.1e-4 (÷2.2) |

Under Black-Scholes the smoothed digital is the closed form (zero variance).

**Delta under Heston below Feller** (`delta`: common-random-number central bump of S0 by 1e-4 relative on each estimator, level 0, 252 daily steps for the digital and the up-and-out, 200,000 i.i.d. paths; "largest" is the share of the largest path in Σ d²: near 1 is the signature of infinite variance):

| Product | Estimator | Delta | Variance | Kurtosis | Largest |
|---|---|---|---|---|---|
| digital | hard | 2.00 ± 0.22 | 9,497 | 2,379 | 0.012 |
| | `lastStepDigital` | 2.10 ± 0.12 | 2,938 | 7,144 | 0.038 |
| | **smoothed** | **1.989 ± 0.004** | **3.7** | **5.2** | 0.000 |
| up-and-out | hard | 0.52 ± 0.03 | 222 | 7,859 | 0.046 |
| | `knockOutAbove` (#369) | 0.539 ± 0.009 | 15.9 | **80,236** | **0.615** |
| | **smoothed** | **0.549 ± 0.001** | **0.18** | **3.4** | 0.000 |
| phoenix | hard | 0.17 ± 0.37 | 27,960 | 16,103 | 0.169 |
| | #370 L3 | 0.19 ± 0.19 | 6,933 | 29,227 | 0.236 |
| | **smoothed** | **0.029 ± 0.013** | **34.7** | 181 | 0.011 |

- This is #372's defect (WP 27 §14.18) seen in numbers: the conditioned writings' delta carries 1/(√v √dt) and one path in 200,000 holds 62 % of the up-and-out's Σ d². The smoothed delta's slope carries 1/(S0 c_t) instead, c_t the whole horizon's √v: its variance is 800 times (digital), 90 times (up-and-out) and 200 times (phoenix) lower, with a kurtosis of 3 to 5 for the digital and the up-and-out. The phoenix's 181 comes from its early dates (c_t ∝ t), still finite and far from the others'. The three agree within their errors; the smoothed one is the only one whose error bar means something.
- Under Black-Scholes the same: the up-and-out's delta variance is 0.016 against 1.14 (#369) and 316 (hard); the phoenix's 1.33 against 368 and 21,815.
- No smoothing width: the smoothed estimator is a conditional expectation, unbiased (up to the quadrature error measured above, zero for the affine models). It would replace both the `# eps:` second runs under Heston and the zero delta under rough Bergomi.

**Decision.**
1. **Adopted: the analytic preintegration for the models whose variance does not depend on the spot's orthogonal Brownian motion** (Heston, Bates, rough Bergomi; Black-Scholes as the limit), for the price and above all for the greeks of digitals, knock-outs and autocalls: one path a path, finite-variance pathwise greeks where #369 and `lastStepDigital` have none. Issue #747. The first lot (Heston and Black-Scholes, CPU, digitals and daily knock-outs) is in the library since 2026-12-21, opt-in (§ #747).
2. **Adopted: numerical smoothing as the multilevel level estimator under local vol for products with few indicators per path** (digitals and daily knock-outs: one or two roots whatever the number of dates). MLQMC cost ÷25 (digital) and ÷6.8 to ÷8.1 (up-and-out) against the library's conditioned writings, β = 1 (log-Euler) and 2 (Milstein before dates), kurtosis bounded. Issue #748; the CPU side is in the library since 2026-12-19, opt-in (§ #748).
3. **Not adopted: the phoenix and other many-indicator autocalls under local vol and Heston.** Eight roots a path cost 67 path evaluations and the price gains nothing at equal cost (MLMC ×2.2 to ×3.2, MLQMC ×1.4 to ×1.6 dearer than #370 L3 from 0.05 % on, Heston RQMC ×1.2). #370 L3 stays the autocall's price route; its greeks under Heston are covered by direction 1 (delta variance ÷200).
4. **SLV** (`auto`'s model for these products on SPY; measured since, § #747: adopted for the adjoint, not for the price) is neither affine nor measured here: its leverage depends on S, so it needs the Newton route of direction 2 with the variance path held fixed. It is the follow-up step of #747, to be measured first.
5. **#370 L4 (the coupon by Russian roulette in the greeks' run)** is made unnecessary under Heston by direction 1, which removes the coupon's smoothing without a roulette; under local vol and Black-Scholes the phoenix's greeks already come from the conditioned writing with only the coupon smoothed.

**Caveats.** The prototype is the CPU, one surface (the skewed 5 × 3, not SPY's grid), one Heston parameter set, equal time steps; its times are not the library's kernels'. The Newton route's GPU cost (a Newton loop of varying length per path, 17 path replays regenerated from the Sobol index) is the open question of #748, measured there before any switch. The quadrature's bias (6e-7 relative for the up-and-out at 8 nodes) is the only approximation: § #748 makes it exactly unbiased (the hard payoff of the path's own draw, with the rule's polynomial as control variate), so the precision rule holds.

Run (CPU, 5 threads by default, `QM_NS_THREADS`): `qm_numerical_smoothing_study mlmc ko euler 100000 4`, `... mlqmc phoenix before 12 6`, `... rqmc heston digital 0 14`, `... delta heston ko 200000`, `... bias phoenix 20000`, `... check lv phoenix 200000` (each prints its table; `QM_NS_NODES`, `QM_NS_TOL`, `QM_NS_ADAPTIVE`). The equal-error extrapolation: `benchmarks/numerical_smoothing_equal_error.py <output> "<### header>" 0.002 0.0001`. Output of the runs of 2026-12-17: `benchmarks/results/2026-12-17-374-numerical-smoothing.txt`.

## § #707. Sobol past the Joe-Kuo table: Owen's padding (2026-12-17)

**Status: done.** The padding P1c (§ "Default switch") and P5 (§9) planned and §28 worked around is in place; nothing of it remains open.

**The problem.** The harness case `prod_european-call_slv_andersen_case_ii` (SLV on leverage 1, Andersen's case II, 15.016 years, 800,000 paths, the Price page's request) draws 30,276 gaussians a path in its halved run (504 steps a year, two draws a step, every step halved for the bias estimate), more than the 21,201 dimensions of the Joe-Kuo direction table. The GPU refused the run ("more draws per path than the 21201 Sobol dimensions"), and Auto priced it with the CPU's pseudo-random stream, a single PCG32 stream on one thread: 222-260 s, 16.62838 ± 0.0530. The same cap sent long multi-asset and long local-vol runs to the CPU, refused the GPU AAD route, and stopped multilevel QMC at `MlmcStop::DeviceCapacity` (§28).

**Which runs pass 21,201 draws at the site's steps** (two for the bias estimate's halved run): SLV, 2 draws x 504 steps x 2 = 2,016 a year: past 10.5 years. Heston (QE, 64 steps a year): past about 80 years, never in practice. Local vol, 252 x 2 = 504 a year: past 42 years for a plain run; multilevel QMC level L draws 2^L times its level 0, so a long product reached the cap at level 5-6 (§28's one-touch: level 6, 22,784 draws). Multi-asset: n x 504 a year (three assets: past 14 years). Bates: 4 draws a step. One mechanism covers them all.

**The method.** Coordinate j >= 21,201 of point p of a replicate is `sobol_pad_uniform(sobol_pad_key(key), p, j)`: a Philox4x32-10 uniform of counter (j, tag, p, 0) under a key mixed (SplitMix64's finaliser) from the replicate's scramble key. This is Owen's padding of a low-discrepancy point with independent uniforms (Owen 1998, *Latin supercube sampling*; not in the kbase). Each coordinate stays uniform and independent of the others' randomisation, so each replicate stays an unbiased estimate and the replicates i.i.d.: the RQMC error bars hold unchanged (Glasserman 2003, §5.4, `glasserman-monte-carlo-methods-financial-engineering`). What padding gives up is only the stratification of the padded coordinates, and the Brownian bridge (§2.4 of WP 19) hands those to the finest midpoints of the path, where the integrand's variance is not: "the initial coordinates of Sobol' LDS are much better distributed than the later high dimensional coordinates ... reserves other coordinates to fill in finer details" (Hok & Kucherenko 2021, `arxiv-2106.08421`, §7; the low effective dimension under the bridge: Bianchetti, Kucherenko & Scoleri 2015, `arxiv-1504.02896`, §5). The alternative, a larger direction table, has nothing to gain past effective dimension tens to hundreds and would still end somewhere.

Below 21,201 coordinates nothing changes: the same shifts (`shifts_for(dim)` as before), the same points, the same bits (`Sobol.PaddedBeyondTheTableKeepsTheTablesBits` checks the first 21,201 coordinates of a padded sequence against the unpadded one).

**The code.** `utils/sobol.hpp` (`sobol_pad_key`, `sobol_pad_uniform`, `sobol_table_dimension`; `SobolSequence` takes any dimension >= 1, its directions and Gray-code state over the table only); `engines/mc/sobol_bridge.hpp` (the flat point's `coord(j)` pads past the table; the view carries one pad key a replicate) and `sobol_bridge_host.hpp` (`SobolTables::pad_key`; the coupled multilevel tables give the coarse and the fine grid the same key, so the padded coordinates still couple the two paths: `Mlmc.CoupledSobolTablesPastTheTableStillCouple`, 22,000 / 44,000 coordinates); `gpu::sobol_uniforms` pads too. The refusals went: the generic engine's switch to pseudo-random, `gpu_refusal`, the GPU AAD route's, and both multilevel QMC capacity checks (`LevelBeyondCapacity` stays for the tests' fake device; no production code throws it any more).

One GPU change came with it: a Sobol unit's scratch was two vectors of `dim` doubles (raw point and gaussians); the raw point is only read under the principal components (n reads a coordinate), so the bridge and the plain point now keep one (`sobol_rows_per_thread`, `script_units.cuh`). At 30,276 draws a launch was bounded by memory (2,048 threads x 30,276 x 16 bytes = 992 MB a logical block, about 8 blocks a launch within half the free memory): halving it doubles the threads a launch, the same results (launch size never changes the logical-block tree).

**Measured** (two V100s shared with other agents' tests, page request through the qmharness production adapter, warm kernel cache unless said):

| Andersen case II, SLV, 800k paths | Before | After |
|---|---|---|
| Device, draws | CPU, PCG32 one stream | GPU, Sobol RQMC 16 x 65,536, dim 30,276, bridge, padded |
| Time, with AAD greeks (page request) | 222-260 s | 22.5 s (39.3 s first run, kernels compiled) |
| Time, price only (`greeks_method="none"`) | | 8.7 s (30.9 s before the scratch change, same bits) |
| Price ± displayed error | 16.62838 ± 0.0530 | 16.68130 ± 0.0226 (seed 1) |
| Exact (Andersen 2008, Prop. 3, at 15.016 y; Choi & Kwok 2023, `arxiv-2301.02800`, Table 1 gives 16.64922292 at 15 y) | 16.65963 | |

The same request twice gives the same bits (16.6813015517128 both times). Heston on the same case: 3.7 s warm (dim 7,696).

*Across seeds* (price only; mean ± its error, z against 16.65963; ratio = sd of the prices / rms of the displayed errors):

| Run | Seeds | Mean | z | sd | rms error | ratio |
|---|---|---|---|---|---|---|
| 15 y padded Sobol, 200k | 48 | 16.6601 ± 0.0134 | +0.04 | 0.0926 | 0.0838 | 1.10 |
| 15 y Philox (GPU), 200k | 16 | 16.6407 ± 0.0198 | -0.96 | 0.0792 | 0.1008 | 0.79 |
| 15 y padded Sobol, 800k | 12 | 16.6511 ± 0.0131 | -0.65 | 0.0453 | 0.0366 | 1.24 |
| 15 y Philox (GPU), 800k | 12 | 16.6355 ± 0.0110 | -2.21 | 0.0379 | 0.0481 | 0.79 |
| 10 y Sobol (dim 20,184, not padded), 200k | 32 | 13.2779 ± 0.0106 | | 0.0601 | 0.0531 | 1.13 |
| 10 y Philox (GPU), 200k | 32 | 13.2734 ± 0.0165 | | 0.0932 | 0.0784 | 1.19 |

The padded runs' errors cover the spread as the unpadded 10-year run's do (ratios within their noise: ±18 % at 16 seeds, ±10 % at 48; #689 measured the error's coverage on 256 seeds); the price agrees with the exact value. Case II's heavy variance tail (xi 0.9, kappa 0.3, Feller violated) leaves Sobol little to gain over Philox at 15 years whatever the padding: by the displayed errors 1.1-1.3 times less variance a path, not resolved by the 12-16 seed spreads.

*The padding's own cost, isolated* (a scratch program on the CPU: Heston full-truncation Euler at 504 steps a year over 10 years, 10,080 coordinates, the engine's `BridgedGaussians`, `SobolSequence` with coordinates past K replaced by `sobol_pad_uniform`; variance of a replicate's mean over 64 replicates of 4,096 points, ±18 %):

| Coordinates kept Sobol (K of 10,080) | 10,080 (none padded) | 7,056 (30 % padded, as at 15 y) | 1,000 | 64 | 0 (Philox) |
|---|---|---|---|---|---|
| xi = 0.2 | 0.0313 | 0.0305 | 0.0303 | 0.0450 | 0.304 |
| xi = 0.9 (case II), 16,384 points | 0.0608 | 0.0916 | | | 0.0664 |

Under a smooth integrand (xi = 0.2) Sobol divides the variance by 10, and padding 90 % of the coordinates loses nothing measurable; only Sobol on the first 64 coordinates alone (32 bridge dates) costs 1.45. Under case II all three agree within their noise (QMC itself barely gains there).

**Tests.** `Sobol.PaddedBeyondTheTableKeepsTheTablesBits`, `Sobol.PaddingIsUniformAndUncorrelated` (mean and lag-one correlation of 1.2 M padded uniforms within 4 standard errors), `SobolBridge.FlatPointEqualsTheGenericEngines` (a 21,400-coordinate SLV-like layout: the flat point the kernels run equals `SobolSequence` + `BridgedGaussians` bit for bit), `Mlmc.CoupledSobolTablesPastTheTableStillCouple` (replaces `MultilevelQmcRefusesWhatSobolCannotDraw`), `SamplerDefault.BeyondSobolsDimensionsThePathStaysSobol` (was `...RunsPseudoRandom`); GPU: `GpuVanillaTest.SobolPointsAreBitIdenticalToCpu` over 21,265 dimensions, `GpuSobolIsTest.PaddedSobolBeyondTheTableMatchesTheCpu` (SLV, 3 years at 4,000 steps a year, 24,000 draws: GPU = CPU within `cpu_gpu_tolerance.hpp`, digital shift and Owen, same bits run after run).

**Displayed numbers.** Prices move only for runs past 21,201 draws a path, which were pseudo-random on the CPU (or, for multilevel QMC, stopped at the capacity level with a bias warning): now Sobol on the GPU, within their errors of the old values. The harness case runs well inside its quick (60 s) and full-run (120-180 s) timeouts: no change needed in AgenticEnv.

## § #752. A user's script warned when a fuzzy run resets a flag inside its own test (2026-12-17)

WP 26 § #743 (branch `batch16/743-athena-fuzzy-flag`) measured the bias of
`if alive = 1 and spot() >= b then ... alive = 0` under the fuzzy evaluator:
the discrete test `alive = 1` interpolates to `alive`
(`DomainProcessor::discrete_band`), `and` is a min, and the `if` blends what
its branches assign with the condition's degree, so the reset removes
`min(alive, d) * alive` instead of `d * alive`: a bias of the order of the
width (athena, Black-Scholes: +0.86 / +2.81 / +8.90 at 0.3 / 1 / 3 %), where
the writing as Savine's smoothed barrier (Modern Computational Finance, 2018,
§6.3: the flows paid times the flag) is of the width's square. #743 checks
the library's templates with a Python token lint; a script typed on the
Scripting page had no check.

**The fact.** `ScriptAnalysis::fuzzy_self_referencing_flags`
(`scripting/visitors/script_analyzer.hpp`, `detail::FuzzyFlagScan`), read
off the parsed script after `DomainProcessor`, lists the flags such that:

- the variable is only ever set to a number (every event, the historical
  ones too);
- an `if`'s condition holds an *interpolated* discrete comparison reading it
  (`discrete` with `discrete_eps > 0`, not folded) -- exactly the
  comparisons `FuzzyEvaluator::comparison` ramps;
- that `if`'s branches assign it, directly or in a nested `if`;
- the variable can hold an interior value in a fuzzy run: some future
  assignment sits under a condition whose degree can be interior, or reads
  such a variable (a greatest fixpoint, so a flag that guards its own
  crisp reset stays crisp). A condition is crisp when `FuzzyEvaluator`
  pushes 0 or 1: `exercise()` / `call()` (`push_condition`), a folded
  comparison, a discrete one on crisp variables, and `and` / `or` / `not`
  of crisp ones; any other comparison is smoothed. Historical events are
  replayed by the hard evaluator and blur nothing.

So the issuer-callable note's `called` (set under `call()` alone) is not
reported, a running maximum (`best = spot()`, no flag, no discrete test) is
not, and `if done = 0 then if spot() < 90 and exercise(...) then done = 1`
is (the `and` with a smoothed test makes `done` interior).

**Where it shows.** The binding's `validate_script` analysis carries it by
name (`fuzzy_self_referencing_flags`, also in the `/script/validate`
schema); `pricing_service._fuzzy_self_referencing_flags` adds the warning
`fuzzy_self_referencing_flag` to a scripting pricing response whose request
runs fuzzy (single- and multi-asset routes), shown by the Scripting page's
existing warning list (`ModelWarnings`). Prices are not changed: the hard
run has nothing to smooth, and the fuzzy run is priced as asked.

**Scope.** A counter (`n = n + 1`) tested in the `if` that increments it is
blended the same way; first left out, it is reported since § #755, which
measured its bias (first order) and dropped the "only ever set to a number"
rule. Tests: `tests/testScriptAnalysis.cpp` (`ScriptAnalysis.*Flag*`,
`ScriptAnalysis.ACounter*`), `api/tests/test_fuzzy_self_referencing_flag.py`.

## § #721 The multi-asset library products' smoothed greeks (2026-12-17)

**Problem.** Altiplano, himalaya, the worst-of autocall and the worst-of
reverse convertible compare spots with crisp conditions. On the Pricing page
their adjoint greeks came from the hard run: the pathwise derivative of a
step is zero, so they missed what the jumps contribute (a
`greeks_hard_threshold` warning), and #696's second order was refused. The
one-asset products had their widths since §5; these four were "not
covered" because they were forward-started then.

**Method.** The one-asset mechanism, not a fork: `# eps:` and `# greeks:` in
the template, `pricing_service._price_library_script` running `separate`
(price from the unsmoothed run, greeks and second order from a second run
smoothed at the width). One change of unit: on several underlyings every
condition compares **performances** `spot(i) / s_i`, so one width serves
every asset whatever its price, and the width is eps itself, not eps * s0
(`Template.on_performances`, `product_templates.template_width`; a template
that smooths `level * s_i` on several underlyings is refused at load).
Savine sets the width as "x % of the spot both ways" (*Modern Computational
Finance*, 2018, §6.3); on a performance that is x % of each asset's initial
level.

Measured as §5 and #642 did (scratch scripts, not kept: `measure.py`
captures the `qm.price_script` call the page makes): the Pricing page's
default requests (AAPL, MSFT, GOOGL; 'auto' = local vol on the three Dupire
surfaces of 2026-12-16, and correlated Black-Scholes; 20,000 Sobol paths,
seed as the page), at fixed levels (the first date's fixing held, as the
page's delta). Reference delta: the central difference of the hard price at
spot_i +- 1 %; reference vega: asset i's vol (Black-Scholes) or its whole
local-vol grid (local vol) +- 1 vol point; common draws, multilevel off,
2^18 points, 8 seeds. Each width: the bias from 4 runs at 2^18 points, the
noise from 16 page runs (sd over seeds), the delta rmse
sqrt(bias^2 + noise^2) in % of the reference; the vega bias in % of the
reference; the smoothed price against the page's unsmoothed price, in page
errors. The rule is §5's: the width minimising the delta rmse among those
whose vega bias stays below 5 % (our own line: no paper states one).

**Two script rewrites first, the hard prices unchanged to the bit** (checked
on every page request, and by `api/tests/test_multi_asset_smoothing.py`):
- *Altiplano* compared spots to levels (`spot(0) < barrier * s0`): at a
  width of 0.01 that smoothed nothing on a $300 stock. Now `spot(0) / s0 <
  barrier`.
- *Worst-of autocall*: its flows sat under `if alive = 1` and set `alive =
  0` inside. Smoothed, the `if`'s degree is `alive * d`, so a redemption
  removes `alive^2 d` instead of `alive d` and leaves part of a redeemed
  path alive: a price bias of the **order of the width** (+1.9, +5.6, +18,
  +51 at 0.1, 0.3, 1, 3 %, Black-Scholes, 16 paired seeds), against the
  width's square for a correct blend. Now every flow is paid times
  `alive`, as Savine's smoothed barrier multiplies its payoff by `alive`
  (§6.3): -0.005, +0.02, +0.06, +0.45. The same pattern in the one-asset
  athena autocall: #743 (+2.9 at 1 % against +0.03 rewritten; fixed in § #743).
- *Himalaya*: a removed stock's performance was -1000, so a smoothed
  removal moved it by 1000 times its degree. Now `in_i * performance` (0
  for a removed stock, below any remaining one).

**Measured** (2026-12-17, V100s shared). Delta rmse per asset (%), vega bias
per asset (% of the reference, or absolute where the reference is near 0):

| product | model | hard (before) | 0.3 % | 1 % | 2 % | 3 % | 5 % | 7 % |
|---|---|---|---|---|---|---|---|---|
| worst-of autocall | BS | delta 89/84/82; vega +82/+74/+70 % | 15/9/11; +0.4/+0.3/+0.4 % | 7.1/5.1/5.8; +0.2/0.0/+0.5 % | 4.3/3.6/3.1; +0.3/+0.4/+0.4 % | 3.0/2.3/2.3; +0.9/+0.8/+0.6 % | **3.0/1.9/1.7; +2.5/+2.1/+1.9 %** | 2.8/1.9/1.1; +4.7/+4.0/+3.5 % |
| worst-of autocall | LV | 77/75/76; +79/+67/+70 % | 20/14/8; -0.6/0.0/-1.2 % | 11/7.0/6.2; +0.9/+0.1/+0.3 % | 5.8/4.5/4.1; +1.1/0.0/+0.1 % | 5.9/3.5/3.8; +1.4/+0.3/+0.6 % | **3.9/2.9/2.9; +2.4/+0.8/+1.7 %** | 3.1/2.5/2.4; +3.8/+1.5/+3.0 % |
| worst-of reverse convertible | BS | 78/73/71; +78/+72/+70 % | 14/7.3/6.3; +1.1/-1.3/-1.0 % | **5.5/3.4/4.8; -0.2/-0.3/+0.1 %** | 6.7/4.7/4.3; -0.4/+0.3/+0.9 % | 10/5.7/4.4; -2.5/+0.8/+1.8 % | 20/7.5/5.5; -6.8/+2.8/+4.3 % | |
| worst-of reverse convertible | LV | 50/53/51; +59/+54/+52 % | 14/7.7/8.9; -0.3/-1.3/-0.2 % | **7.0/4.2/5.0; +0.1/+0.6/+0.1 %** | 5.7/4.6/4.8; -1.5/+1.4/+1.1 % | 4.6/3.6/3.6; -2.0/+1.7/+2.5 % | 6.2/3.0/2.4; -3.8/+3.5/+4.1 % | |
| altiplano | BS (vega ref 10/7.4/7.4) | 17/21/21; +22.6/+25.6/+24.7 | 9.4/6.6/7.9; -0.8/-0.5/+0.5 | **5.3/3.6/3.5; -0.1/-0.6/+0.1** | 3.4/2.8/2.7; +1.6/+1.1/+1.3 | 2.3/2.1/2.8; +3.4/+3.2/+3.1 | 2.0/2.3/1.9; +8.6/+8.6/+8.8 | |
| altiplano | LV (vega ref -1.5/3.0/3.0) | 19/32/26; +30.4/+24.9/+22.4 | 12/19/15; +0.2/-2.3/-3.3 | **6.6/17/9.2; +0.2/-1.9/-3.1** | 4.6/18/8.5; +0.5/-1.4/-2.2 | 3.9/17/7.7; +1.9/0.0/-1.3 | 2.2/17/7.1; +5.4/+3.4/+2.3 | |

(altiplano's vega reference is the cancelling sum of a basket call's and the
barrier's; its bias is given in vega units, next to one page run's vega
noise: 6.4/3.8/4.1 under Black-Scholes and 6.5/41/16 under local vol at 1 %.)

**Chosen** (`# greeks: separate` for all three: the task keeps the price
from the unsmoothed run, and the smoothed prices move by -1.7 (worst-of
reverse convertible, local vol, 1 %) and +2.1 (worst-of autocall,
Black-Scholes, 5 %) page errors):
- **worst-of autocall 5 %.** 7 % is the rule's optimum under both models
  (0.3-0.6 point of delta rmse better), but its vega bias under
  Black-Scholes, 4.7 +- 0.1 %, sits on the 5 % line: 5 % keeps half of it
  (2.5 %). 10 %: vega +9 %.
- **worst-of reverse convertible 1 %.** 2 % and 3 % are better under local
  vol (5.1, 4.0 rms) and worse under Black-Scholes (5.3, 7.2, the delta
  bias growing to 8.5 % on asset 0); 1 % is the best compromise of the two
  (5.5 and 4.6 rms), its biases below 1.1 %.
- **altiplano 1 %.** Wider widths lower the delta rmse, but the vega bias
  under Black-Scholes reaches 15-17 % of the reference at 2 % (+1.1 to +1.6
  for a vega of 7-10); at 1 % it is 0.1-0.6 +- 0.9. Under local vol MSFT's
  delta noise (17 %) is the local-vol adjoint's own, the same unsmoothed
  (18 %) and at every width.
- **himalaya: no width** (`# greeks: unsmoothed`, a new mode for eps-less
  templates). Its only jump is which of two tied best performers is
  frozen: swapping two equal performances moves the payoff by an amount of
  either sign, so the hard adjoint misses little (Black-Scholes: delta
  bias -4.0/+1.1/+3.0 %, vega +5.2/-1.2/-2.5 %; local vol, assets 0 and 1:
  -2.0/-1.8 %, vega +3.7 %/+25 +- 37 %), while every width adds a noise of
  order jump / width (Glasserman 2003 §7.2.3: the smoothing trades a bias
  for a variance): under Black-Scholes, delta rmse 19-394 % from 0.1 % to
  5 %, 10-17 % from 10 % to 30 % with delta biases of 2-13 % and vega
  biases of 3-36 %. Its greeks stay
  unsmoothed; the generic warning (which says they can read zero) is
  replaced by an info, `greeks_unsmoothed_measured`, that gives these
  numbers. Its second order stays refused (Vibrato covers one
  underlying): #744. GOOGL's delta and vega under local vol are
  unusable at three years on every multi-asset product, smoothed or not
  (the everest's too, which has no comparison): the local-vol adjoint on a
  spiky long end of its grid, #742.

**Second order.** The smoothed runs give #696's gamma matrix and each
asset's vanna and volga (the bump on the GPU's adjoint). Gamma diagonal
against a second difference of the hard price (spot +- 2 %, 8 x 2^18
points): worst-of autocall BS -0.0101/-0.0074/-0.0186 vs
-0.0111/-0.0072/-0.0181 (+- 0.0006/0.0004/0.0014), LV
-0.0360/-0.0106/-0.0242 vs -0.0334/-0.0115/-0.0230 (+- 0.0010/0.0004/0.0009);
worst-of reverse convertible BS -0.0108/-0.0076/-0.0159 vs
-0.0098/-0.0073/-0.0174 (+- 0.0006/0.0003/0.0009), LV
-0.0338/-0.0120/-0.0231 vs -0.0335/-0.0106/-0.0243 (+- 0.0006/0.0004/0.0007);
altiplano's is within its noise of 0. Every difference is within two
combined errors, and one page run's gamma error (0.002-0.016) is larger
than any of them.

**The page, before -> after** (default requests, seed 1; prices unchanged to
the bit):

| request | delta before -> after (reference) | vega before -> after (reference) |
|---|---|---|
| worst-of autocall LV | 0.185/0.203/0.303 -> 0.866/0.797/1.252 (0.862/0.812/1.281) | -58/-125/-114 -> -277/-377/-363 (-289/-387/-375) |
| worst-of autocall BS | 0.052/0.095/0.191 -> 0.428/0.590/1.031 (0.448/0.575/1.054) | -57/-115/-141 -> -310/-431/-471 (-317/-441/-483) |
| worst-of reverse convertible LV | 0.425/0.363/0.655 -> 0.845/0.795/1.222 (0.888/0.783/1.342) | -104/-156/-175 -> -241/-341/-326 (-258/-342/-363) |
| worst-of reverse convertible BS | 0.091/0.147/0.278 -> 0.374/0.517/0.900 (0.395/0.532/0.955) | -60/-113/-130 -> -250/-381/-403 (-268/-395/-429) |
| altiplano LV | 0.318/0.261/0.363 -> 0.404/0.314/0.506 (0.388/0.316/0.491) | +29/+42/+22 -> -2.7/+17/-9.7 (-1.5/+3.0/+3.0) |
| altiplano BS | 0.320/0.253/0.403 -> 0.375/0.335/0.484 (0.384/0.320/0.509) | +34/+34/+32 -> +14.7/+4.6/+12.5 (+10.1/+7.4/+7.4) |
| himalaya | unchanged | unchanged |

The delta of the two worst-of products goes up two- to eightfold, their
vega threefold: the unsmoothed adjoint saw only the continuous part. The
second order, refused before, is now shown for the three.

**Cost.** `separate` adds the unsmoothed price-only run. End to end through
the service, the market cached, on the GPU: first order 0.3 -> 0.4 s under
local vol, 0.1 -> 0.1-0.2 s under Black-Scholes; the second order (refused
before) 1.3-2.6 s under local vol, 0.3-0.5 s under Black-Scholes. `scripts/page_budget.py` now
times what the page runs (the bench's adjoint with the comparisons
smoothed, `eps`, plus its `price` mode for a `separate` product) on the CPU
fallback: see the commit for its numbers.

**Tests.** `api/tests/test_multi_asset_smoothing.py` (the headers, the unit,
the price to the bit, each asset's smoothed vega within 5 % + 4 errors of a
vol bump where the unsmoothed one misses 65-80 %, the rewrites' hard prices
to the bit, the autocall's first-order bias gone, the himalaya's info);
`GpuMultiAssetLocalVolTest.SmoothedLibraryProductsMatchTheTape` (the GPU's
smoothed price and risks against the CPU tape's, and the second order's
rows against the tape's bumped risks, within `cpu_gpu_tolerance.hpp`).

## § #743 A flag tested in the `if` that resets it: the athena autocall (2026-12-17)

**Problem.** A fuzzy `if` blends every variable its branches assign with its
condition's degree; `and` is a min, and the discrete test `alive = 1` of a
0 / 1 flag interpolates to `alive` (`DomainProcessor::discrete_band`). In the
athena autocall, `if alive = 1 and spot() >= autocall * s0 then ... alive =
0` therefore removed `min(alive, d) * alive` instead of `d * alive` at the
second date: a path half redeemed at the first date and well above the level
at the second kept `alive (1 - alive)` and went on paying. Smoothed price
minus hard price, Black-Scholes, spot 100, vol 25 %, 8 paired seeds of 50,000
paths (one page error 0.12): **+0.86, +2.81, +5.77, +8.90, +15.6** at 0.3,
1, 2, 3, 5 % -- of the order of the width, as § #721 found on the worst-of
autocall. The price is the unsmoothed run's (`separate`), but the greeks
come from the smoothed run and carried the derivative of this bias.

**Fix.** The flows are paid times `alive` and the flag reset under the
spot's test alone, as Savine's smoothed barrier multiplies its payoff by
`alive` (*Modern Computational Finance*, 2018, §6.3; kbase
`savine-modern-computational-finance-aad`). Same product: the hard price is
unchanged to the bit on the page's four default requests (Black-Scholes,
local vol, Heston, SLV, on the GPU: 963.2292303356588, 955.2091616061679,
962.7955403656754, 962.8995658105368) and in `api/tests/test_fuzzy_flags.py`.
Smoothed minus hard after: **+0.009, +0.020, +0.105, +0.245, +0.70**
(+- 0.01-0.04) at the same widths, the width's square.

**Width re-measured** (`qm_gpu_fuzzy_eps_bench 16`, §5's surface and rule,
the product started on the valuation date). Delta rmse / vega bias, % of the
reference:

| width | 0.1 % | 0.3 % | 1 % | 2 % | 3 % | 4 % | 5 % | 7 % | 10 % | 15 % |
|---|---|---|---|---|---|---|---|---|---|---|
| as written | 15.9 / +3.2 | 8.0 / -1.3 | 4.5 / -3.2 | 3.2 / -6.3 | 2.7 / -9.7 | | 2.8 / -16.8 | | | |
| rewritten | 8.0 / +2.6 | 4.6 / -0.5 | 2.2 / -0.1 | 1.5 / -0.0 | 1.1 / -0.0 | 1.0 / +0.1 | **0.9 / +0.1** | 1.2 / -0.1 | 2.1 / -0.1 | 4.7 / -0.1 |

The old writing's vega bias crossed the 5 % line at 2 %, which had capped
its width at 1 %; rewritten, the vega bias stays within 0.1 % up to 15 %,
and the rule's optimum is **5 %** (`# eps: 0.05`, `separate` kept: the
smoothed price there is +0.70, 5.7 page errors under Black-Scholes).

**The page, before -> after** (default requests, seed 1, risks per unit of
the risk factor; error of one run in brackets):

| request | delta | other first-order risks |
|---|---|---|
| Black-Scholes | 0.468 (0.021) -> 0.497 (0.001) | vega -557 -> -539, rho -892 -> -876 |
| local vol | 0.948 (0.082) -> 0.857 (0.021) | rho -680 -> -675 |
| Heston | 0.317 (0.025) -> 0.372 (0.007) | v0 -210 -> -190, kappa -4.44 -> -3.94, theta -829 -> -780 |
| SLV | 0.343 (0.027) -> 0.376 (0.005) | v0 -220 -> -208, theta -805 -> -768, rho -6.8 -> -9.4 |

The deltas move by 6 to 17 %, one to two of their former errors, and their
errors fall four- to twentyfold (the wider width).

**The library swept.** A token lint, `product_templates.self_referencing_flags`,
found in a script a flag (a variable only ever set to a number) tested in
the condition of an `if` that assigns it, nested `if`s included. Over the 57
library scripts and their parts it found the athena only (the worst-of
autocall was rewritten in § #721); `parse` refuses a template that has it,
so it cannot come back. Since § #755 that check is the C++ analyzer's fact
(§ #752), the lint is gone. The scripting assistant's memory-coupon autocall
example had it too: rewritten the same way, and its prompt says to pay a
flag's flows times the flag. (Its issuer-callable note keeps `if called = 0`:
`called` is set under `call()`, a crisp decision in fuzzy mode, so it never
blends.) A measured guard over the whole library (|smoothed - hard| < k
page errors under Black-Scholes) was not taken: at their chosen widths the
second-order bias of several `separate` products is 4 to 7 page errors
(one-touch +0.61, twin-win -1.67, range accrual -0.11, worst-of reverse
convertible -1.48, worst-of autocall at 5 % +1.33; their prices are the
unsmoothed run's), so k would have to be about 8, a weak guard where the
syntactic check is exact. The Scripting page's own scripts are not checked
(the fuzzy switch on a user's script): #752.

## § #755 One check for self-referencing flags; a counter's smoothed bias (2026-12-17)

**One check.** `product_templates.parse` refused a library template through
#743's token lint, and the Scripting page warned through #752's C++ fact
(`ScriptAnalysis::fuzzy_self_referencing_flags`): two checks of one pattern,
which disagreed on the issuer-callable note's `called` (set under `call()`
alone, crisp in fuzzy mode: the lint reported it and its test whitelisted it
by hand). `parse` now renders each template and each part at its default
terms, dated from its own first date, and refuses a non-empty
`qm.validate_script(...)["analysis"]["fuzzy_self_referencing_flags"]`
(`product_templates.fuzzy_self_referencing_flags`); the lint and the
whitelist are deleted. Over the 63 rendered library scripts and parts and
the 19 assistant examples both checks agreed before the switch (none, but
the lint's `called`), so no template is newly refused. Loading the library
calls the parser 63 times: 0.6 s once (`templates()` is cached).

**The counter, measured.** "Pays 100 once, the third time the spot is at or
above 105", eleven monthly dates, Black-Scholes, spot 100, vol 25 %, rate 3 %,
dividend 1 %; 8 seeds of 50,000 Sobol paths, the smoothed and the hard run on
the same draws (one page error 0.063 on a price of 51.77). Two writings of
the same product, the hard prices equal to the bit on every seed:

- *A*: `if n < 3 and spot() >= 105 then n = n + 1; if n = 3 then pays 100
  endIf endIf`: the counter tested (`n < 3`, discrete, interpolated over
  n in [2, 3] by `DomainProcessor::discrete_band`) in the `if` that
  increments it;
- *B*: `if spot() >= 105 then n = n + 1; if n = 3 then pays 100 endIf
  endIf`: the increment under the spot's test alone, the count read by an
  inner `if` that does not assign it.

Smoothed minus hard price (+- one standard error of the paired mean):

| width (% of spot) | 0.1 | 0.3 | 1 | 3 |
|---|---|---|---|---|
| A (counter tested where incremented) | -0.302 +- 0.006 | -0.865 +- 0.006 | -2.336 +- 0.011 | -3.965 +- 0.008 |
| B (increment under the spot alone) | +0.004 +- 0.002 | +0.009 +- 0.004 | +0.093 +- 0.008 | +0.711 +- 0.011 |

Log-log slopes: A 0.97 (0.1 to 0.3 %), 0.83 (0.3 to 1 %), 0.48 (1 to 3 %,
saturating); B 1.97 (0.3 to 1 %) and 1.85 (1 to 3 %). Writing A is **first
order** in the width, 14 page errors at 0.3 %, 37 at 1 %; B is second order,
as a correct blend is (Savine, *Modern Computational Finance*, 2018, §6.3:
the smoothed barrier's alive * payoff, a call spread of half-width s around
the level; the book defers the systematic treatment to its scripting volume
and to Bergomi's note on smoothing, neither of which is in the kbase corpus,
so the order is our measurement). The mechanism is § #743's: with n interior
the `and` is min(degree of n < 3, d), so an increment near the cap is cut
by the counter's own degree (a decomposition of the bias between that cut
and the inner `n = 3` tent was not measured).

The adjoint delta at the same widths (8 seeds, against the hard price's
central difference at spot +- 1, 2.444 +- 0.011) shows no bias beyond its
noise in either writing: A 2.426 / 2.470 / 2.412 (+- 0.03), B 2.479 / 2.467
/ 2.473 (+- 0.02) at 0.3 / 1 / 3 %. The price bias is nearly flat in the
spot here; the price is still off, and a product whose greeks come from the
smoothed run carries the price bias's derivative wherever it is not flat.

**So the fact is widened** (`detail::FuzzyFlagScan`): any variable read by
an interpolated discrete comparison in the condition of an `if` whose
branches assign it, and that can hold an interior value in a fuzzy run, is
reported, whatever it is assigned; the "only ever set to a number" rule is
dropped. The API keeps the name `fuzzy_self_referencing_flags` and its
warning. A running maximum is still not reported: `spot() > best` is no
discrete comparison. A token scan of the library and the examples with that
rule found only the crisp `called`, so nothing in the library becomes
refused. Test: `ScriptAnalysis.ACounterIncrementedInTheIfThatTestsItIsFound`
(writing A reported, B and a counter stepped under `call()` alone not).

## § #744 The himalaya's second order: the bump on its hard adjoint (2026-12-18)

**Problem.** A hard script that compares the spot took Vibrato for its second order, and Vibrato covers one underlying: the himalaya's gamma matrix, vannas and volgas were empty on the Pricing page. Its first-order greeks are already the hard adjoint's, measured closer to a bump of the price than any smoothing width (§ #721: bias up to 4.0 % on the delta, 5.2 % on the vega).

**Change.** `simulate_script_second_order(..., jumps_measured)` and the binding's `second_order_jumps_measured`: the caller vouches that the payoff's jumps were measured to cost the hard adjoint less than its error, and the second order is the bump on the GPU's hard adjoint (central differences of the first-order risks, spot ±1 %, vol ±25 bp, Sobol, each pair on the same points), the method saying what it differentiates. The API sets it only for a library product marked `# greeks: unsmoothed` priced as the library prices it, not when the request asks for fuzzy itself. Of the issue's three options this is (b); (a), Vibrato on several underlyings, does not cover a jump at a mid-life date (Giles 2009 §5), and (c), conditioning the selection, is research.

**Why it can hold.** The himalaya's payoff is continuous except where two best performers tie: swapping which one is frozen moves the rest of the path's payoff by an amount of either sign. A pathwise derivative misses that jump's share (Glasserman 2003 §7.2.2); the bump of that derivative misses the share of its derivative. What matters is whether the miss is small against the estimator's own error, which only a measurement says.

**Measured** (`benchmarks/himalaya_second_order_744.py`, the Pricing page's default request on AAPL / MSFT / GOOGL, market of 2026-12-16, production settings `chain_iv` + `essvi`). The page's second order over 16 seeds at its 20,000 paths, against central second differences of the hard price on common random numbers (Sobol RQMC on the GPU), at H = 2 % and 4 % of the spot (their gap is the differences' own O(H²) bias, Glasserman §7.1), vanna as the cross difference in spot and vol, volga at vol ±2 points.

Black-Scholes, reference 64 seeds × 20.48 M paths:

| quantity | page (mean of 16 ± se) | one run's sd / mean reported se | reference H = 2 % | H = 4 % | (page − ref) / one run's sd |
|---|---|---|---|---|---|
| gamma[0,0] | 1.1263e-3 ± 4.6e-5 | 1.84e-4 / 1.53e-4 | 9.793e-4 ± 2.7e-5 | 9.970e-4 ± 9.6e-6 | +0.80 |
| gamma[0,1] | 1.0739e-3 ± 2.3e-5 | 9.3e-5 / 8.9e-5 | 1.0343e-3 ± 5.1e-6 | 1.0365e-3 ± 1.5e-6 | +0.42 |
| gamma[0,2] | 1.7158e-3 ± 3.2e-5 | 1.29e-4 / 1.39e-4 | 1.6338e-3 ± 7.8e-6 | 1.6320e-3 ± 2.8e-6 | +0.63 |
| gamma[1,1] | 6.260e-4 ± 2.5e-5 | 1.00e-4 / 9.4e-5 | 5.893e-4 ± 1.5e-5 | 6.116e-4 ± 5.5e-6 | +0.36 |
| gamma[1,2] | 1.2791e-3 ± 2.9e-5 | 1.15e-4 / 1.00e-4 | 1.2904e-3 ± 6.4e-6 | 1.2838e-3 ± 2.2e-6 | −0.10 |
| gamma[2,2] | 1.6854e-3 ± 7.0e-5 | 2.80e-4 / 2.35e-4 | 1.4669e-3 ± 4.0e-5 | 1.5314e-3 ± 1.3e-5 | +0.78 |
| vanna[0] | 0.052 ± 0.030 | 0.118 / 0.083 | −0.0094 ± 0.0031 | −0.0078 ± 0.0016 | +0.52 |
| vanna[1] | 0.041 ± 0.014 | 0.058 / 0.063 | 0.0513 ± 0.0027 | 0.0542 ± 0.0012 | −0.18 |
| vanna[2] | 0.116 ± 0.032 | 0.127 / 0.093 | 0.1085 ± 0.0036 | 0.1161 ± 0.0017 | +0.06 |
| volga[0] | 98 ± 12 | 50 / 64 | 132.9 ± 2.4 | | −0.70 |
| volga[1] | 70 ± 16 | 63 / 53 | 81.8 ± 2.1 | | −0.18 |
| volga[2] | 62 ± 10 | 42 / 47 | 82.7 ± 1.8 | | −0.50 |

Every figure is within 0.8 of one run's spread of the reference, and the reported error is that spread to within 25 % (the replicates' spread, 16 of them). The diagonal gammas average 3 to 15 % above the price's: at 320,000 paths and 8 seeds the bump on the hard adjoint gave gamma[0,0] 1.040e-3 ± 6e-6, gamma[1,1] 6.08e-4 ± 4e-6, gamma[2,2] 1.510e-3 ± 8e-6, 3 to 6 % above the reference, which is the jumps' share the hard adjoint misses; the rest of the page's excess at 20,000 paths is the noise of a central difference of a 20,000-path delta (its mean over 16 seeds is not yet converged at that size). That bias is a third of one run's error or less: the acceptance of the issue ("within the bump's own error") holds under Black-Scholes. The volgas sit below the reference by 0.2 to 0.7 of a run's error, the vanna of AAPL above by 0.5; none is significant against a single run, but a volga averaged over many runs would show the miss, and the page says the method differentiates the hard adjoint.

Local vol (each asset on the Dupire surface of its stored chain, the vol direction a parallel shift of its grid), reference 32 seeds × 5.12 M paths:

| quantity | page (mean of 16 ± se) | one run's sd / mean reported se | reference H = 2 % | H = 4 % | (page − ref) / one run's sd |
|---|---|---|---|---|---|
| gamma[0,0] | 1.4672e-3 ± 3.5e-5 | 1.42e-4 / 1.62e-4 | 1.5018e-3 ± 5.7e-5 | 1.5514e-3 ± 1.9e-5 | −0.24 |
| gamma[0,1] | 1.1158e-3 ± 2.2e-5 | 8.9e-5 / 8.6e-5 | 1.0954e-3 ± 9.7e-6 | 1.1128e-3 ± 4.0e-6 | +0.23 |
| gamma[0,2] | 1.7610e-3 ± 3.4e-5 | 1.35e-4 / 1.43e-4 | 1.7682e-3 ± 1.4e-5 | 1.7663e-3 ± 5.2e-6 | −0.05 |
| gamma[1,1] | 8.013e-4 ± 2.8e-5 | 1.14e-4 / 9.6e-5 | 7.564e-4 ± 4.4e-5 | 7.899e-4 ± 1.3e-5 | +0.40 |
| gamma[1,2] | 1.3548e-3 ± 2.5e-5 | 9.9e-5 / 1.09e-4 | 1.4120e-3 ± 1.8e-5 | 1.4040e-3 ± 5.8e-6 | −0.58 |
| gamma[2,2] | 2.5417e-3 ± 7.7e-5 | 3.07e-4 / 2.75e-4 | 2.3167e-3 ± 8.8e-5 | 2.4644e-3 ± 3.1e-5 | +0.73 |
| vanna[0] | 0.108 ± 0.022 | 0.088 / 0.079 | 0.026 ± 0.009 | 0.018 ± 0.005 | +0.92 |
| vanna[1] | 0.075 ± 0.018 | 0.073 / 0.066 | 0.062 ± 0.007 | 0.053 ± 0.003 | +0.18 |
| vanna[2] | 0.149 ± 0.028 | 0.110 / 0.101 | 0.114 ± 0.010 | 0.127 ± 0.006 | +0.32 |
| volga[0] | 139 ± 17 | 68 / 64 | 112.5 ± 6.7 | | +0.39 |
| volga[1] | 82 ± 12 | 48 / 49 | 62.3 ± 5.6 | | +0.41 |
| volga[2] | 65 ± 13 | 51 / 51 | 74.1 ± 6.0 | | −0.18 |

**Verdict.** Under both models every gamma, vanna and volga of the page is within one run's error of the hard price's second difference (|page − ref| ≤ 0.92 of one run's spread), and the reported error is that spread within 25 %: the issue's acceptance holds, and the page now carries the himalaya's second order. The one figure at the edge is AAPL's vanna, above the price's by about 0.06 to 0.08 in both models (0.52 and 0.92 of a run's error; 2 to 3.4 standard errors of the 16-seed mean): the vanna differentiates the hard vega, whose miss was the largest of the first order (5.2 %, § #721), and AAPL's reference vanna is near zero, so the miss shows relatively. It is within what one run can resolve; a run with many more paths would see it, which the method line states (it differentiates the hard adjoint).

## § #748. Numerical smoothing as the level estimator of digitals and daily knock-outs, CPU side (2026-12-19)

**Status: CPU side done (design items 1 to 4), opt-in, read by nothing on the site. GPU side measured on a prototype on 2026-12-27 and not adopted: see the end of this section.** A script that does not opt in keeps its bits (checked: `qm_mlmc_conditional_bench 4000 3 before` prints the same output before and after).

**What exists.** `ScriptSettings::numerical_smoothing` makes `ScriptedProduct` carry a `SmoothingPlan` (`core/smoothing_plan.hpp`): the levels where its payoff jumps or has a corner, read off the script by `scripting/visitors/smoothing_planner.hpp`, with `knockOutAbove/Below` and `lastStep*()` as the thresholds they replace. The planner refuses, with the reason, a script whose levels are not few and known today (running extrema, averages, levels on a fixing to come, flags tested on many dates, rebates, several assets). Only the multilevel level samplers read the plan (`mlmc_detail::LevelSampler`, hence MLMC and MLQMC); a plain run ignores it. The model provides `log_spot_tangent()` (local vol: log-Euler and Milstein); the others are refused. The engine knows levels, not products.

**The estimator** (`engines/mc/numerical_smoothing.hpp`), checked against Bayer, Ben Hammouda & Tempone (`arxiv-2003.05708`):

| Step | Paper | Here |
|---|---|---|
| split | W = t y / √T + B (eq. 2.6) | the same, on the normalised draws: y = d·z, z_B = z − y d, d_k = √(Δt_k/T). Valid for i.i.d. draws, bridged Sobol points and a finer level's sums alike |
| roots | Newton, under monotonicity and growth conditions (2.3, 2.4) | Newton on the path and its tangent, bracketed on [−12, 12] because the conditions are not guaranteed for a discretised local vol; one root per barrier side for all its dates, that of max_d (ln S_d − ln L_d). Tolerance 1e-6 |
| preintegration (2.10) | Gauss-Laguerre in y on each side of the root (2.11) | Gauss-Legendre in u = N(y), 8 nodes a piece: a constant piece is exact with one node, no piece is infinite, several roots are only more pieces. A piece whose first and last nodes pay the same is taken as constant |
| coupling (3.1) | fine and coarse share y and B | the same, each its own roots |
| what is left | error II, O(M_Lag^{−s/2}) + O(TOL_Newton) (3.4), kept small by tuning | removed, see below |

**Unbiased: a departure from the issue's design.** #748 planned the 64-node rule less the 8-node one on a fraction of the paths. That leaves the 64-node rule's error and whatever the root search got wrong. Instead, the Gauss-Legendre rule on a piece *is* the exact integral of q, the polynomial through its node values, and the path's own y has not been used: it is a draw of N(0, 1) independent of B. So the sample is

  Σ rules + P(y) − q(N(y)),

the hard payoff with q as its control variate. Its expectation given B is the integral of the hard payoff whatever the nodes, the Newton tolerance or a missed root: each level's expectation is exactly E[P_l − P_{l−1}], and the sum telescopes to E[P_L]. It costs one path evaluation a sample. Shown without Monte Carlo by `GivenTheBridgeTheSampleAveragesToTheHardPayoffWhateverTheNodes`: bridge by bridge the sample averages to the hard payoff within 1e-10, with 8 nodes, with 2, and with a plan whose levels were deleted (where the rule alone is off by more than 0.1).

**Measured** (`qm_mlmc_numerical_smoothing_bench mlmc 100000 4`, the skewed 5 × 3 surface, daily dates, levels 0..4, smoothed against conditioned on the same draws; z is the paired difference in standard errors; cost = (Σ √(V_l C_l))² in model steps, which the machine's load does not change):

| Product, scheme | z, levels 0..4 | z, sum | V_0 conditioned → smoothed | β | kurtosis of the corrections | path evaluations a sample | cost | gain |
|---|---|---|---|---|---|---|---|---|
| digital, log-Euler | -0.80 / 0.43 / 1.35 / 0.00 / -0.82 | -0.73 | 2,014 → 3.18 | 0.45 → **1.00** | 76-190 → 3-3 | 7.0 | 1,348,000 → 83,480 | ÷16.15 |
| digital, Milstein | -0.89 / 0.02 / -0.98 / -1.31 / 2.90 | -0.89 | 2,014 → 2.18 | 1.47 → **2.01** | 106-551 → 6-7 | 7.0 | 538,500 → 5,494 | ÷98.02 |
| up-and-out, log-Euler | -1.40 / 0.36 / -1.09 / -0.39 / -0.35 | -1.45 | 55.5 → 2.66 | 0.51 → **0.99** | 99-341 → 4-4 | 18.6 | 47,560 → 29,130 | ÷1.63 |
| up-and-out, Milstein | -1.33 / -0.11 / 0.40 / 0.40 / -1.02 | -1.33 | 55.3 → 2.65 | 1.47 → **2.00** | 96-317 → 4-4 | 18.6 | 35,140 → 24,670 | ÷1.42 |
| double knock-out, log-Euler | -0.09 / -0.82 / 0.77 / -0.04 / -0.15 | -0.10 | 51 → 4.17 | 0.45 → **1.00** | 73-253 → 15-20 | 21.0 | 46,750 → 53,130 | ÷0.88 |
| double knock-out, Milstein | -0.30 / -0.43 / -0.71 / 0.91 / 0.64 | -0.33 | 51.3 → 4.15 | 1.52 → **2.00** | 73-262 → 17-21 | 21.0 | 33,990 → 44,600 | ÷0.76 |
| double no-touch, log-Euler | 0.00 / -0.51 / 0.60 / 0.59 / -1.93 | -0.05 | 1,942 → 334 | 0.41 → **1.00** | 42-125 → 14-15 | 10.1 | 1,854,000 → 1,888,000 | ÷0.98 |
| double no-touch, Milstein | -0.19 / 0.67 / 0.46 / 1.81 / 1.37 | -0.05 | 1,941 → 331 | 1.42 → **2.00** | 43-128 → 14-20 | 10.1 | 1,324,000 → 1,620,000 | ÷0.82 |

With QMC (`mlqmc 4096 4`: 32 digitally shifted replicates, V per point; the two estimates have separate error bars here):

| Product, scheme | z, levels 0..4 | z, sum | V_0 conditioned → smoothed | V_4 | cost | gain |
|---|---|---|---|---|---|---|
| digital, log-Euler | 0.44 / -0.05 / 1.12 / -0.95 / -1.05 | 0.06 | 11.8 → 0.0162 | 3.64 → 0.052 | 202,400 → 12,080 | ÷16.75 |
| digital, Milstein | 0.09 / -0.09 / -0.14 / -0.37 / -0.91 | 0.04 | 6.88 → 0.0122 | 0.00381 → 2.8e-05 | 3,949 → 121 | ÷32.55 |
| up-and-out, log-Euler | -1.83 / -1.40 / -0.51 / 0.68 / -0.91 | -2.13 | 3.21 → 0.132 | 0.0673 → 0.00015 | 11,130 → 3,046 | ÷3.66 |
| up-and-out, Milstein | -1.60 / -0.09 / 0.33 / -0.68 / -0.37 | -1.59 | 3.07 → 0.133 | 0.00828 → 3.4e-05 | 5,759 → 2,191 | ÷2.63 |
| double knock-out, log-Euler | -1.65 / -1.80 / 0.07 / 0.77 / -1.14 | -1.92 | 6.08 → 0.288 | 0.0674 → 0.00063 | 14,050 → 9,785 | ÷1.44 |
| double knock-out, Milstein | -1.43 / -0.38 / 0.75 / -1.63 / -0.96 | -1.49 | 6 → 0.294 | 0.00751 → 8e-05 | 8,432 → 5,722 | ÷1.47 |
| double no-touch, log-Euler | -1.33 / 1.14 / 0.47 / 0.66 / -0.82 | -1.10 | 289 → 16.3 | 5.81 → 0.063 | 772,700 → 284,500 | ÷2.72 |
| double no-touch, Milstein | -1.07 / 1.38 / 0.31 / -1.56 / -1.34 | -0.95 | 278 → 16.3 | 0.466 → 0.0028 | 388,300 → 163,300 | ÷2.38 |

**Acceptance on the CPU.**
- *Unbiased within 2 standard errors at every level and for the sum: 94 of the 96 comparisons*, where 4 to 5 beyond 2 are expected by chance from an unbiased estimator. So the criterion is not met to the letter on the first runs. The two beyond were repeated on fresh seeds, with more paths, and the differences shrink to nothing resolved:
  - the up-and-out's QMC sum (log-Euler, −2.13, led by level 0 at −9.2e-3 ± 5.0e-3). Level 0 again: −4.8e-3 ± 2.2e-3 (z −2.16, 16,384 points), then −2.0e-4 ± 8.8e-4 (z −0.23) and −3.6e-4 ± 1.0e-3 (z −0.36) with 65,536 points: the first repeat is past 2 again, the three together are −6.3e-4 ± 6.3e-4 (z −1.0). The four barrier rows share level 0's Sobol shifts, which is why their z there have the same sign.
  - the digital's level 4 (Milstein, +2.90: +4.8e-4 ± 1.7e-4). Again: +1.4e-4 ± 0.8e-4 (z 1.67, 400,000 paths) and +0.4e-4 ± 0.6e-4 (z 0.63, 800,000). The two repeats together are at z 1.5; with the first run, 2.3. The conditioned correction's kurtosis (380 to 680) makes its error bar the weak side here. The smoothed level alone is 5.13e-4 ± 1.3e-5 on 30 PCG32 seeds and 4.97e-4 ± 1.3e-5 on 30 Mersenne Twister seeds, and its spread over the seeds is the reported error (variance ratio 1.2 ± 0.26 and 1.3 ± 0.26).
- *β ≥ 0.9 in log-Euler and ≥ 1.8 with Milstein before the dates: met*, 0.99 to 1.00 and 2.00 to 2.01 (plain Monte Carlo, as #748 measured them; with QMC the variance of 32 replicates is too noisy a β to judge).

**What it is worth.** In model steps and with plain Monte Carlo, the up-and-out gains little (÷1.4 to ÷1.6) and the double barriers *lose* (×1.02 to ×1.3): a smoothed sample costs 10 to 21 path evaluations, and level 0, which dominates, is only 6 to 21 times quieter. The corrections are 20 to 134 times quieter. With QMC every product gains, ÷1.4 to ÷3.7 on the barriers and ÷17 to ÷33 on the digital. The prototype's ÷6.8 to ÷8.1 for the up-and-out was in seconds and in its own path code, so it is not comparable with a step count; the step count says the GPU's "3 × faster" is not won in advance for the barriers. 

In seconds, with plain Monte Carlo (cost of the levels 0 to 4 at a fixed variance, conditioned / smoothed; two pinned cores, quiet machine, 2026-12-19, `qm_mlmc_numerical_smoothing_bench time 2000 4 3`): the smoothed sample costs less than its step count says, so every product gains.

| Product | Log-Euler | Milstein before the dates |
|---|---|---|
| digital | 20.3 | 106.8 |
| up-and-out | 3.13 | 2.82 |
| double knock-out | 1.91 | 1.63 |
| double no-touch | 2.16 | 1.87 |

**Edge cases tested** (`NumericalSmoothing.*`, 20 tests): no root in the range, a barrier breached whatever y, a strike root beyond the barrier's, corridors whose roots cross, vol 1e-4, a spot on the barrier, several payment dates, models and scripts that must be refused, an explicit GPU refused and Auto priced on the CPU.

**The GPU side** (item 5), what it would need precisely (not adopted, see below):
1. `log_spot_tangent`'s step in the device's local-vol kernel (σ, ∂σ/∂S and, on a Milstein step, ∂²σ/∂S²).
2. The projection z → (y, z_B) after the Brownian bridge, and 7 to 21 replays of the path with the increments regenerated from the Sobol index (storing them is the alternative to measure).
3. The Newton loop: its length varies by path, so lanes wait for the slowest. Measure the divergence, and a fixed iteration count: the correction keeps any such count unbiased.
4. The monitors read off the spot (`fill_hard_monitors`) in place of the conditional steps, and the sample's correction term.
5. The plan passed to the compiled script kernel; `GpuQmcLevel` refuses it today.
6. CPU = GPU within 1e-12 on the same draws; unbiased at every level on SPY's grid; β there.
7. `qm_gpu_mlqmc_conditional_bench` with the smoothed writing: at least 3 × less time to the 0.2 % target on SPY's grid, otherwise "not adopted" here with the numbers; then `scripts/page_budget.py`.

Also not done: the greeks (item 6): the level samplers carry `Real` only, so differentiating the sample needs the AAD route to run multilevel levels first. The opt-in is not exposed in the Python binding or the API, since nothing should use it before the GPU's measurement.

Output of the runs: `benchmarks/results/2026-12-19-748-numerical-smoothing.txt`.

### § #748, GPU side: measured, not adopted (2026-12-27)

**Not adopted.** At the page's target (0.2 % of the price) smoothing on the card takes 3.8 to 5.8 times *longer* than the conditioned writing the site runs. The criterion was at least 3 times less.

**What was measured.** `benchmarks/gpu_numerical_smoothing.cu`: one hand-written kernel for four payoffs under local vol, SPY's eSSVI grid of 2026-12-04 scaled to a spot of 100, daily dates, Milstein steps before the dates. The baseline is the library's own multilevel run (compiled script kernels), on the same card, levels and stopping rule. The prototype favours smoothing on purpose: no script runs, a node's path tests no barrier, a constant piece costs no path, and the points a replicate may start below the library's 1,024. So a "no" here holds for the script kernel.

Times of one run on one V100, server otherwise quiet. The smoothed figure is the best of four starts (16, 64, 256 or 1,024 points a replicate). At 0.2 %: mean over 8 seeds of the median of 3 runs. Finer targets: 2 seeds, 1 run.

| Product | 0.2 %: conditioned / smoothed | 0.05 % | 0.02 % |
|---|---:|---:|---:|
| digital 100, 1 year | 29.8 / 143 ms = 0.21 | 41 / 176 ms = 0.23 | 87 / 376 ms = 0.23 |
| up-and-out call 100/120, 1 year | 112 / 506 ms = 0.22 | 1.50 / 2.06 s = 0.73 | 9.81 / 4.41 s = 2.23 |
| double knock-out call 80/120, 1 year | 153 / 892 ms = 0.17 | 2.06 / 3.22 s = 0.64 | 12.2 / 8.83 s = 1.38 |
| double no-touch 85/115, 6 months | 26.9 / 103 ms = 0.26 | 0.36 / 0.61 s = 0.59 | 2.14 / 1.07 s = 2.01 |

The two estimators agree at every level (|z| ≤ 1.45 at 16,384 points a replicate).

**Why the CPU's gain does not carry over.** The smoothing does what it promised: its variance is 6 to 118 times lower at level 0 and 11 to 389 times lower at levels 1 to 3. But a sample costs a chain of paths, one after the other on the same thread (the draw's own path, the first guess, Newton's, one a node): 5 to 28 paths a fine sample. The conditioned run is close to the card's floor at this target: at most 8,192 points a replicate and three levels, 27 to 153 ms. For the digital and the double no-touch, a lower variance has nothing left to save. For the two knock-outs, the total number of path steps is about the same on both sides, as the CPU's step count said it might be.

**Tighter targets.** The gap closes as the target tightens, because the variance then decides and not the launch. At 0.05 % smoothing is still 1.4 to 4.3 times slower. At 0.02 %, which a request reaches only with 5 million paths, the most the API takes, it is 1.4 to 2.2 times faster on the barriers and still 4.3 times slower on the digital. That is under the factor of 3, with a kernel that favours it, so points 1 to 5 above are not to be written. If a use at 0.02 % appears, the up-and-out is where to start again.

The CPU side stays as it is: opt-in, tested, used by nothing on the site.

Output of the runs: `benchmarks/results/2026-12-27-748-numerical-smoothing-gpu.txt`.

## § #754. A long path's Sobol bridge run forward, not stored (2026-12-19)

**Status: studied, not adopted.** The bits are the same and the scratch falls by a factor of 1,000, but the price is no faster at 30,240 draws a path and 29 % slower at 15,120. Nothing of the production kernels changed; the prototype and its tests are on the branch `batch18/sobol-bridge-scratch-prototype`.

**The premise** (§ #707, issue #754). The bisection bridge needs a whole Sobol point before the first increment, so a thread keeps its path's gaussians in global scratch: 30,276 doubles (242 KB) for SLV over 15 years, 496 MB a logical block of 2,048 threads, about a third of a wave of the card a launch. Taken away, the launches would fill the card and the price would follow.

**The method tried.** Any order of construction is allowed as long as each value is drawn given the two closest dates already known (Glasserman 2003, §3.1.1, `glasserman-monte-carlo-methods-financial-engineering`). The bisection is a binary tree over the dates; walked forward, date s needs the nodes between s and the nearest later date already built, each with its left end W(s - 1), just used, and its right end the last value built ahead. What is kept is the stack of those values, one a level of the tree: 30 doubles a thread (14 levels and W(s - 1), two factors) instead of 30,276. Each variate keeps its Sobol coordinate, weights and operations, so the gaussians are the same bits: checked draw by draw on the host (1 to 10,700 dates, jumps' extra draws, digital shift and Owen, past the Sobol table, a multilevel level's two grids), and on the GPU against the stored bridge (local vol, Heston, SLV; spot control, importance sampling, Owen).

**Measured** (Andersen case II call, SLV on leverage 1, 15 years, 800,000 paths asked, price only, two V100s, warm kernels, three runs a side interleaved; the cards otherwise idle, the host at load 20; the price and its error the same 17 digits on both sides):

| Draws a path | Stored bridge | Run forward |
|---|---|---|
| 15,120 (504 steps a year) | 1.76 - 1.82 s | 2.28 - 2.30 s |
| 30,240 (1,008 steps a year, the halved run) | 4.58 - 4.61 s | 4.64 - 4.70 s |

**Why** (ncu, one launch at 15,120 draws, `qm_script_plain_r64`):

| | Stored | Run forward |
|---|---|---|
| Threads a launch | 63,488 | 524,288 |
| Paths a second, one card | 284,000 | 213,000 |
| Instructions a warp | 17.8 M | 18.4 M |
| Warp cycles an instruction | 13.4 | 24.1 |
| Local-memory loads / stores a warp | 76 k / 45 k | 212 k / 76 k |

The launch does fill the card, but the work is the same (+3 % instructions) and each instruction waits longer. The bridge's state, the Sobol point and the inverse normal now live across the path's step in one loop, under the kernel's 64-register cap, and spill: 2.8 times the local loads, with the device memory twice as busy (45 % of its peak against 24 %). The stored bridge runs two tight loops one after the other, and at 15,120 draws its launch already holds 0.7 of a wave. Memory bounded the launch, not the throughput.

**What is left.** Streaming pays only if the spills go: a 128-register build of the streamed kernel (half the threads resident), or the bridge advanced a few dates at a time into a short buffer, which keeps the two tight loops apart. Both start from the prototype and are to be timed at 30,240 draws first, the only size where the stored bridge is short of threads. Independently of speed, the prototype would let a long path run when another process leaves little memory on the card.

## § #747. The analytic preintegration in the library: digitals and daily knock-outs, CPU (2026-12-21)

**Status: on the site for ten products under Heston and four of them under SLV since 2026-12-29 (last subsection); opt-in in the library. Done on the CPU: Heston and Black-Scholes, the site's scripts on 16 paired seeds and the second order, Bates' jumps, rough Bergomi, knock-outs with a rebate, SLV's adjoint (one subsection each, below). On the GPU: Black-Scholes and Heston; SLV's risks (its own subsection). The binding and the API take it product by product: what the site shows changes only when a product's header says so.** First lot, opt-in (`ScriptSettings::preintegration`, off by default). Heston (log-Euler and QE as the library steps them) and Black-Scholes, prices and adjoint greeks, on the CPU, for scripts whose indicators compare the spot with levels known today. At that lot nothing on the website read it and the Python binding did not expose it. What this first lot left is listed at its end.

**The method** is § #374 lead 1's. Given everything a path draws except y = W_⊥(T) / √T, ln S(t) = A(t) + c(t) y, with c(t) = √(1 − ρ²) Σ √v⁺ Δt / √T (σ t / √T under Black-Scholes). A level L has one root, (ln L − A) / c, and a barrier side the first of its dates' roots. The payoff is integrated over y between the roots (`engines/mc/preintegration.hpp`, conditional Monte Carlo: Glasserman 2003 §7.2.3; Bayer, Ben Hammouda & Tempone, `arxiv-2111.01874` §2.2).

- *Payoffs affine in one date's spot between the roots* (digitals, calls, puts, rebates; the planner proves it from the script). The integrals of 1 and S over a piece are closed forms, and a two-node rule exact for both gives the piece's integral from two runs of the script. No quadrature error and no root tolerance.
- *The others* (a power, payments on several dates' spots) take 8 Gauss-Legendre nodes with the rule's polynomial as control variate of one draw in every piece, as § #748: unbiased whatever the nodes, in the price and in the pathwise derivative.
- *The adjoint* tapes A, c, the roots and the closed forms. The nodes are held fixed, which is exact because the rule is exact for every parameter value.
- *Where it plugs in.* `SmoothingPlanner` (shared with § #748) says what the script allows; the model answers `prepare_affine_log_spot()`. `simulate` and `simulate_aad` use the route when both agree. No engine looks at a product type.
- *Outside the rules* the flag changes no bit: running maxima, levels fixed later, averages, `vol()`; local vol, |ρ| = 1. Multilevel refuses a preintegrated run; so did the GPU, until its kernels (below). `simulate_aad_multi` ignores the flag and prices as without it (it differentiates several payoffs at once, a script has one, and nothing in production calls it); the adjoint on several threads takes it, bit for bit the serial run (`Preintegration.TheBitsDoNotDependOnTheThreads`); the generated adjoint takes it since the last lot, the second order since the second.

Two changes of the planner reach § #748's plans too: a condition on `vol()` is now refused (it was accepted and would have read a stale value), and `df()` counts as constant between roots.

**Acceptance** (issue #747), for this lot's scope. Bench `qm_preintegration_bench`, daily monitoring over a year, steps of 1/252; "study" is § #374's Heston (Feller 0.19), "SPY" the fit of 2026-11-18 (Feller 0.13); "today" is `lastStepDigital` and `knockOutAbove` / `knockOutBelow`.

| Criterion | Result |
|---|---|
| Smoothed = hard within 2 SE | **No bias found; the letter is not met on every seed.** See below |
| AAD = bump of the smoothed price | **Met**: 1e-6 relative on the same paths, all 8 parameters above Feller; spot, rate and dividend below |
| Vega-type risks below Feller | **Not met by the adjoint, by #311, not by the payoff**: log-Euler's full truncation makes the derivatives to v0, κ, θ, ξ, ρ explode. The library already withholds them and bumps on common draws; that route works on the preintegrated price |
| Delta kurtosis below 50, Feller < 1 | **Met**: 5.2 and 5.7 (digital), 3.2 and 5.2 (up-and-out), 3.5 and 5.1 (double), 18.2 and 17.2 (no-touch) |
| Cost at most 1.5 × the hard path | **Met on Heston** (price 0.72 to 0.83, adjoint 0.78 to 1.03) **and on Black-Scholes' barriers** (0.26 to 0.57). **Not met on the Black-Scholes digital** (2.25, adjoint 1.97: 0.28 µs against 0.13 a path), whose variance is zero: one path is the closed form |
| Warning lifted, website, GPU | Not in this lot |

*Prices.* Paired on the same paths, 8 seeds × 20,000 paths for each of 4 laws × 4 products, twice:
- the first time 6 of 128 seeds are beyond 2 SE (5.8 expected from an unbiased estimator), and pooled every pair is below 1.3 SE except the Black-Scholes no-touch, −2.2;
- on fresh seeds (again 6 of 128 beyond 2 SE) that one came out at −1.9. So it was compared with the exact price, the density of the surviving ln S carried date by date (converged to 1e-8). Over 2.5 million paths the preintegrated price is at −1.1, −1.1 and +1.0 SE from it (up-and-out 3.35703, double 3.29059, no-touch 54.86513; SE 0.0009, 0.0009, 0.009): no bias, the earlier differences were the hard estimator's noise. This comparison is now a test, within 2 SE;
- the suite's own comparison (8 products × 3 laws) has one beyond 2 SE, the Heston QE double barrier at 2.1. On 60 fresh seeds × 10,000 paths it is at 1.0. The test therefore judges the 24 together: at most 3 beyond 2 SE, and Σ z² below the 99.9 % quantile of χ²(24);
- the stronger check has no Monte Carlo: given the other draws, the sample equals the numerical integral over y of the hard script on `generate_path`'s own paths, to 1e-10.

*Greeks*, 100,000 paths (delta ± error, variance, kurtosis):

| Law, product | Today | Threshold smoothed, ε = 3 | Preintegrated |
|---|---|---|---|
| study, digital | 1.555 ± 0.038, 145, 1,322 | 2.025 ± 0.017, 28, 6 | **1.984 ± 0.006, 3.7, 5.2** |
| study, up-and-out | −1.05 ± 1.31, 1.7e5, 5.5e4 | 0.500 ± 0.0065, 4.2, 287 | **0.550 ± 0.0013, 0.18, 3.2** |
| study, no-touch | −4.3 ± 3.9, 1.5e6, 8.6e4 | 0.368 ± 0.029, 83, 155 | **0.454 ± 0.007, 4.8, 18** |
| SPY, digital | 1.69 ± 0.49, 2.4e4, 9.9e4 | 2.027 ± 0.017, 28, 6 | **2.008 ± 0.007, 5.0, 5.7** |
| SPY, up-and-out | 1,491 ± 1,025, 1e11, 6.5e4 | 0.514 ± 0.0068, 4.6, 360 | **0.566 ± 0.0015, 0.21, 5.2** |
| SPY, no-touch | 25,640 ± 24,674, 6e13, 9e4 | 0.403 ± 0.029, 85, 208 | **0.467 ± 0.008, 5.8, 17** |
| Black-Scholes, up-and-out | 0.0610 ± 0.0032, 1.04, 16 | 0.0488 ± 0.0050, 2.5, 49 | **0.0597 ± 0.0004, 0.016, 11** |

The website's route for the Heston digital is the third column: the preintegrated delta has 6 to 8 times less variance there, 22 to 24 times less on the up-and-out, and none of its width bias (0.514 against 0.566, 7 SE). That width is 3 % of the spot. The site's barriers use 1 % and less: the second lot, below, measures their bias on 16 paired seeds (far smaller on the up-and-out, large on the double no-touch).

*Prices, Sobol* (32 × 1,024 points, time × variance, today / preintegrated): digital 4.0 (study), 2.2 (SPY), 3.6 (SPY, QE); up-and-out 4.9, 6.9, 3.1; double 5.9, 8.4, 2.9; no-touch 4.3, 5.6, 2.3; Black-Scholes' barriers 47 to 98. As § #374 found, under Heston the price gains a constant factor; the greeks are the reason to use it.

*Variance risks by bumps on common draws*, 8,192 paths: the errors fall by 1.1 to 5 times against today's writing (ρ gains most: 0.25 to 0.05 on the study's up-and-out).

Outputs: `benchmarks/results/2026-12-21-747-preintegration.txt`. Run again: `qm_preintegration_bench check|delta|price|time|crn`. Tests: `Preintegration.*`.

**Before the website switches** (its Heston greeks of digitals and knock-outs):
1. ~~the 16 paired seeds against the `# eps:` widths, on the site's own scripts and grid~~: done, second lot below;
2. ~~the parallel adjoint~~ (`simulate_aad` on a pool takes the route) and ~~the second order~~ (below): done;
3. the flag in the binding and the API, then `last_step_digital_greeks_withheld` lifted for the models and scripts the plan accepts. A script writes `lastStepDigital(K)`; the plan accepts comparisons, so it must be rewritten as `spot() > K`, as `smoothed_last_step` does today;
4. the time on the GPU route it would replace: this one is CPU only.

**What the later lots need.**
- *Bates*: done, below.
- *Rough Bergomi*: done, below.
- *Autocalls.* A hand-written one on flags already works (memory coupon included, tested). The library's athena works when it starts today, as the Pricing page starts it (s0 is then known); a forward start does not. The phoenix: done, below.
- *SLV*: its adjoint is done, below; its price gains nothing.
- *GPU.* A and c accumulated in the Heston kernel, the roots and closed forms per path, the script run twice a piece; CPU = GPU within `cpu_gpu_tolerance.hpp`.
- *The generated adjoint* (WP 27) had no notion of the plan in this lot; done since (generated kernels, below).

### Second lot: the site's scripts on 16 paired seeds, and the second order (2026-12-27)

Still opt-in and read by nothing on the site.

**What is compared.** The library's own files, read from `api/app/product_library` and started today as the Pricing page starts them (s0 = 100 fixed), under SPY's Heston fit of 2026-11-18 (Feller 0.13, r = 5 %, q = 2 %), 64 steps a year besides the script's dates (`HESTON_STEPS_PER_YEAR`), the page's 50,000 paths (65,536 Sobol points, 16 replicates), seeds 1 to 16.
- *Site*: the page's Heston route. The price run is the script as written under QE. The greeks run is Euler, the thresholds smoothed at the product's `# eps:`; gamma is the bump of that adjoint at ±1 %; the variance parameters are bumped on common draws (#311).
- *Preintegrated*: the same runs, seeds and bumps on the preintegrated script, no width.

Products the page prices as signed parts under Heston are measured on their knock-out part. This is Heston only, which the page runs when the user selects it: `auto` never does (`scripting/model_advice.hpp`: SLV for path-dependent scripts, local vol for terminal ones), and this method covers neither.

**Variance and cost.** Variance: the site's over the preintegrated one (reported errors squared, averaged over the 16 seeds, about ±13 %). Time: preintegrated over site, one thread, for the price run, the first-order adjoint and the two bumped adjoints of gamma. Measured on a cloud container, Intel Xeon (family 6, model 167), 4 cores, no GPU.

| Product | Variance: price | delta | rate | gamma | Time: price | adjoint | gamma | Variance × time: price | delta | gamma |
|---|---|---|---|---|---|---|---|---|---|---|
| up-and-out call | 1.9 | 69 | 65 | 839 | 0.47 | 0.75 | 0.75 | ÷4.0 | ÷92 | ÷1,118 |
| double knock-out call | 1.8 | 62 | 62 | 428 | 0.43 | 0.59 | 0.59 | ÷4.2 | ÷105 | ÷726 |
| double no-touch | 2.2 | 43 | 56 | 95 | 0.42 | 0.60 | 0.59 | ÷5.2 | ÷71 | ÷161 |
| shark fin (part) | 1.9 | 98 | 91 | 815 | 0.47 | 0.76 | 0.76 | ÷4.0 | ÷130 | ÷1,073 |
| down-and-in put (part) | 2.3 | 32 | 22 | 607 | 0.48 | 0.71 | 0.71 | ÷4.8 | ÷45 | ÷855 |
| bonus certificate (part) | 1.7 | 36 | 32 | 705 | 0.48 | 0.70 | 0.70 | ÷3.5 | ÷51 | ÷1,008 |
| digital call, digital put | 2.3 | 6.8 | 6.4 | 19 | 0.82 | 1.12 | 1.12 | ÷2.8 | ÷6.1 | ÷17 |
| reverse convertible | 1.6 | 2.5 | 2.2 | 21 | 0.84 | 1.13 | 1.13 | ÷1.9 | ÷2.2 | ÷19 |
| athena | 2.1 | 2.3 | 4.4 | 2.1 | 0.87 | 1.19 | 1.19 | ÷2.4 | ÷1.9 | ÷1.8 |

The variance parameters gain less: ÷1.2 to 3.7 on v0, κ, θ and ξ, ÷8 to 25 on ρ.

These times are the CPU's. The page runs Heston on the GPU, where the preintegration does not exist, so they say nothing of the page's time.

**The width's bias.** Site less preintegrated, paired over the 16 seeds; in brackets, that gap in units of the error the site reports for one run.

| Product (width) | delta | gamma |
|---|---|---|
| double no-touch (1 %) | **−0.246 ± 0.017 on −0.692 (−3.1)** | −0.061 ± 0.014 on −0.621 (−1.2) |
| digital call (3 %) | +0.019 ± 0.006 on 2.003 (+0.9) | 0.000 ± 0.002 on −0.199 (0.0) |
| up-and-out call (1 %) | −0.0069 ± 0.0017 on 0.563 (−0.6) | −0.001 ± 0.002 on −0.009 (−0.1) |
| double knock-out call (1 %) | −0.0061 ± 0.0019 on 0.568 (−0.5) | 0.000 ± 0.002 on −0.009 (0.0) |
| athena (5 %) | −0.023 ± 0.016 on 2.508 (−0.6) | +0.011 ± 0.003 on −0.200 (+0.9) |
| the four others | within 1.6 of its error, below 0.5 of a run's | within 1.6 of its error, below 0.4 of a run's |

- **The double no-touch is the one to look at**: under Heston its displayed delta is 36 % too large in absolute value, three times the error shown with it. Its rate risk is off too (−98.5 against −90.4, 2.4 run errors), and so are v0, κ, θ and ξ (1.3 to 2.1).
- Elsewhere the measured widths do their job: the bias of delta stays below one run's error. Other risks exceed it here and there: athena's rate risk (−870 against −854, 2.5 run errors) and its d²/dS dr (1.3), ρ on the two knock-out calls (1.4), the digitals' rate risk (1.05).
- The first lot's 7-SE bias on the up-and-out was at a width of 3 %, not the site's 1 %.
- The prices of the price runs agree within 2.1 of the paired error on every product.

**Refused by the planner**, hence on today's route: the phoenix (rebates; taken since, below), the ladder (a running maximum), and the scripts that write a level as an `if` on every date (accumulator, barrier reverse convertible, corridor variance swap, one-touch, range accrual, twin-win: 52 to 498 roots against 16).

**The second order.**
- *Bump of the adjoint* (`simulate_aad_bumped_second_order`): takes the preintegrated route with no change, since its runs are `simulate_aad`'s. The delta is continuous, digitals and daily barriers included, so nothing is missed. The bump of ±1 % against ±0.25 % moves gamma by 1.6 % at most, below one run's error on every product.
- *Adjoint over tangent* (`simulate_aad_second_order`): new. It is exact, with no width and no bump, for the spot, rate and dividend rows **when all the levels are on one date** (digitals, vanillas, one barrier date). Differentiated twice in v0, κ, θ, ξ or ρ it is not usable under Heston: Euler's max(v, 0) is a kink of the model, not of the payoff, and the estimate explodes (v0 on SPY's digital: 2e8 ± 2e9). It gives the closed form under Black-Scholes and the bump's limit in O(h²) under Heston.
- *Levels on several dates are refused there*, with an error naming the other method. For a knock-out, when a parameter moves the first date to knock out changes; the integral's derivative jumps at that change and a pathwise second derivative does not see it. On a weekly double no-touch it misses 9 % of gamma (0.0150 ± 0.0021 of 0.159, `Preintegration.LevelsOnSeveralDates…`). The rule reads the dates only, so it also refuses a sum of independent digitals, which has no such jump.
- The tangent brings little over the bump: the same variance, and 138 µs a path against 169 for the row under Heston, 252 steps, one thread, price and delta included in both.

**What it says for the site.** The case for switching is the greeks of the daily barriers, gamma first, and the double no-touch's delta. It is weak for the athena, and for the reverse convertible outside gamma. It concerns only a user who selects Heston, and the page runs on the GPU: a GPU route, then SLV (what `auto` picks for these barriers), come first.

Outputs: `benchmarks/results/2026-12-27-747-preintegration-site.txt`. Run again: `qm_preintegration_bench site api/app/product_library 50000 16 4` (37 minutes on 4 cores), `site-time api/app/product_library 4096 3`, `tangent 4096`.

### Bates' jumps (2026-12-27)

The jumps are independent of W_⊥: their log sum goes into A(t), and the intensity's likelihood-ratio score multiplies the integral. Daily knock-outs, which the model refuses with jumps because its last step is then a mixture, are priced, and so is `lastStepDigital` (refused too until WP 43, which writes it as the simulated threshold): the preintegration reads the thresholds they stand for.

SPY's fit with λ = 0.5 a year, jump mean −0.1, jump vol 0.15; daily monitoring, one year. Delta: 2 seeds × 400,000 paths. Time: the adjoint, one thread. Container, Intel Xeon, 4 cores, no GPU.

| Product | Writing | Delta | Variance | Kurtosis | µs a path |
|---|---|---|---|---|---|
| digital | width 1 % | 1.5315 ± 0.0094 | 70.5 | 29 | 45.7 |
| | width 3 % | 1.5343 ± 0.0053 | 22.0 | 8.5 | 46.0 |
| | preintegrated | **1.5241 ± 0.0025** | 4.87 | 14 | 50.1 |
| up-and-out | width 1 % | 0.3324 ± 0.0038 | 11.7 | 298 to 332 | 86.2 |
| | width 3 % | 0.2738 ± 0.0029 | 6.85 | 132 | 86.4 |
| | preintegrated | **0.3474 ± 0.0007** | 0.40 | 16 | 72.9 |
| double no-touch | width 1 % | 0.109 ± 0.017 | 222 | 157 to 167 | 104.3 |
| | width 3 % | −0.031 ± 0.013 | 140 | 78 | 105.6 |
| | preintegrated | **0.152 ± 0.004** | 13.7 | 95 to 669 | 72.0 |

- *Against #747's criteria.* Given the other draws the sample is the hard script's integral to 1e-10; the adjoint is the bump at 1e-6 in every parameter, λ included (the bump reweights the same jumps by their likelihood; v0, κ, θ, ξ, ρ above Feller only, #311). **Kurtosis below 50: met by the digital and the up-and-out, not by the double no-touch.** A jump that lands next to a barrier in the first weeks meets a slope c(t) near 0: deltas of 200 to 280 on single paths. The variance stays finite on discrete dates.
- *The price* gains little: variance ÷1.4 to 1.7, in 0.85 to 0.93 of the hard script's time.
- *λ's risk* stays noisy, being a likelihood ratio: variance ÷1.1 to 1.8 against a 3 % width on the digital and the no-touch, ÷5 on the up-and-out.
- *Merton.* With the variance frozen the digital's price and six risks are Merton's series, over 200 seeds.
- *Found on the way.* A root beyond |y| = 37.6 made the adjoint of a payoff integrated by nodes NaN (1 / pdf overflows; 4 paths in 200,000 with these jumps, none seen without): the integration now stops at 37. A bump that takes the intensity below 0 (the bumped second order at λ = 0) is refused: it gave a wrong row.

Outputs: `benchmarks/results/2026-12-27-747-preintegration-bates.txt`. Run again: `qm_preintegration_bates_bench`. Tests: `PreintegrationBates.*`.

### Rough Bergomi (2026-12-27)

The variance reads W1 and the Volterra draw only, so ln S is affine in W_⊥ and the method applies unchanged. The variance has no floor here, so unlike Heston's every risk's adjoint is finite: over a million paths a product, every one read was (spot, η, ρ; ξ0 on the digital).

A calibrated-type set (flat forward variance 0.04, H 0.1, η 1.9, ρ −0.9; r 5 %, q 2 %), 252 steps a year, one year, barriers 80 / 130. 16 paired seeds × 62,500 paths; time: the adjoint, one thread; container, Intel Xeon, 4 cores, no GPU. Widths in % of the spot, the site's in bold.

| Product | Writing | Delta | Variance | Kurtosis | Its bias, paired | µs a path |
|---|---|---|---|---|---|---|
| digital | preintegrated | 1.8944 ± 0.0024 | 5.57 | 3.6 | | 29.6 |
| | **3 %** | 1.8954 | 26.5 | 6.5 | +0.001 ± 0.005 | 31.9 |
| up-and-out | preintegrated | 0.5100 ± 0.0006 | 0.321 | 9.2 | | 35.2 |
| | **1 %** | 0.4928 | 7.52 | 414 | −0.017 ± 0.003 | 53.4 |
| | 3 % | 0.4342 | 4.86 | 155 | −0.076 ± 0.002 | 53.4 |
| double no-touch | preintegrated | 0.4843 ± 0.0035 | 12.2 | 28 | | 34.7 |
| | **0.5 %** | 0.4699 | 243 | 229 | −0.014 ± 0.015 | 71.6 |
| | 1 % | 0.4366 | 158 | 173 | −0.048 ± 0.012 | 71.9 |

- *Against #747's criteria*, all met: the hard script's integral to 1e-10, no bias found on the price (24 comparisons judged together), the adjoint is the bump at 1e-6 in every parameter, delta's kurtosis below 50, no path dearer than the smoothed adjoint's. η's kurtosis reaches 53 on the no-touch.
- *The width's bias disappears.* Against a ±1 bump of the hard script's price, the site's width is off by −0.0163 ± 0.0009 on the up-and-out and −0.015 ± 0.004 on the no-touch; the preintegrated delta by +0.0005 ± 0.0017 and +0.009 ± 0.009. The width also moves η's risk on the up-and-out by 17 %.
- *η and ρ*: variance ÷4.5 to 38 and ÷5 to 32.
- *The price* gains 1.3 to 1.5 in variance.
- *Since #983* the scripts simulate the variance by six exponential factors instead of the whole past. The method is the same, since they too read W1 and the Volterra draw only, and the tests run both on the path, the integral and the adjoint; the times above are the earlier scheme's.
- *Not measured*: the library's own scripts on the page's grid. ξ0 is a parameter in the flat, single-date form only.

Outputs: `benchmarks/results/2026-12-27-747-preintegration-rough.txt`. Run again: `qm_preintegration_rough_bench greeks 62500 16`, `price 50000 16`, `time 32768 5`. Tests: `PreintegrationRoughBergomi.*`.

### Knock-outs with a rebate: the phoenix (2026-12-27)

A knock-out's rebate is paid between the root of the first knock-out over the dates before its own and that over the dates up to it. The planner accepts it for the preintegration only: the multilevel smoothing (§ #748) refuses it as before. Payments on several dates' spots are then exact too, one more run of the script a date and no node. The library's phoenix has at most 8 roots.

The library's scripts at their terms against the page's greeks route (thresholds smoothed at the script's `# eps:`), 16 paired seeds, 65,536 Sobol points (16,384 at 252 steps); time: the adjoint, one thread, container, Intel Xeon, 4 cores, no GPU. "Net" is variance × time.

| Law, steps a year | Product | Variance: delta | gamma | Time, pre / site | Net: delta | gamma |
|---|---|---|---|---|---|---|
| SPY, 64 | phoenix | ÷5.1 | ÷14.8 | 1.76 | ÷2.9 | ÷8.4 |
| | athena | ÷2.3 | ÷2.1 | 1.19 | ÷1.9 | ÷1.8 |
| study, 64 | phoenix | ÷9.5 | ÷23.2 | 1.78 | ÷5.3 | ÷13 |
| | athena | ÷3.1 | ÷3.8 | 1.19 | ÷2.6 | ÷3.2 |
| SPY, 252 | phoenix | ÷5.6 | ÷13.8 | 1.29 | ÷4.3 | ÷11 |
| | athena | ÷2.2 | ÷2.6 | 1.13 | ÷1.9 | ÷2.3 |
| study, 252 | phoenix | ÷10.6 | ÷22.6 | 1.29 | ÷8.2 | ÷18 |
| | athena | ÷2.9 | ÷3.7 | 1.13 | ÷2.6 | ÷3.3 |
| Black-Scholes | phoenix | ÷15.8 | ÷5.2 | 6.6 | ÷2.4 | **×1.3, a loss** |
| | athena | ÷371 | ÷150 | 6.2 | ÷60 | ÷24 |

- *Against #747's criteria.* The integral of the hard script path by path to 1e-12, prices (0 of 60 seeds beyond 2 SE) and the adjoint against its bump: met. **Delta's kurtosis below 50: not met below Feller** (168 to 459 by sample; 27 above Feller, 3.3 under Black-Scholes): a redemption moves the payoff by hundreds at the first date, where the volatility since today varies most. **Cost at most 1.5 times: not met at 64 steps.**
- *What it buys.* As written, the phoenix's delta has no usable variance below Feller (1e7 a path under SPY's fit, 72 % of it from one path). Preintegrated it is 36 (study) and 51 (SPY), against 248 and 252 for the page's smoothing.
- *The price* gains ÷1.1 to 1.3 (variance × time) under Heston at 64 steps, and loses for the phoenix under Black-Scholes.
- *The width's bias* is small: at most 0.6 of a run's error on the phoenix's delta, 0.9 on the athena's under Heston.
- *Dates.* Two roots a date, so the limit of 16 covers 8. With the limit lifted (SPY, 64 steps, variance × time) 9 quarterly dates give delta ÷1.0 and gamma ÷1.7, 21 dates a loss: the limit stays.
- *Found on the way.* The adjoint dropped the risks of a payment worth exactly 0 today (`1 - df(...)` at a zero rate: ρ read 0 instead of 96), in the first lot's code too. Corrected.

Outputs: `benchmarks/results/2026-12-27-747-preintegration-autocalls.txt`. Run again: `qm_preintegration_autocalls_bench site|path|time`. Tests: `PreintegrationAutocalls.*`.

### SLV: the adjoint, roots by Newton (2026-12-27)

The leverage reads the spot, so ln S is not affine in W_⊥; given the variance's draws it is still a function of y. The roots come from a bracketed Newton on plain doubles, then one path a root on the tape gives dy*/dθ = −(∂ln S/∂θ) / (∂ln S/∂y) (`engines/mc/line_preintegration.hpp`; the model gives `spots_on_line`). Pieces where the payoff is constant put no path on the tape; the others take two nodes and one draw as control variate. `simulate_aad` takes the route with the flag on; `simulate` does not.

SPY's market of 2026-12-04, daily monitoring, steps of 1/504, 65,536 Sobol points, 6 seeds (4 for the up-and-out); greeks for 1 % of the spot; time: the adjoint, one thread, container, Intel Xeon, 4 cores, no GPU.

| Product (width) | Delta: smoothed | preintegrated | One run's error | The width's bias | µs a path | Variance × time: delta | gamma |
|---|---|---|---|---|---|---|---|
| digital (3 %) | 1.669 | **1.663** | 0.020 → 0.006 | +0.006 ± 0.008 | 246 → 335 | ÷7.4 | ÷31 |
| up-and-out (1 %) | 3.003 | **3.091** | 0.094 → 0.013 | −0.089 ± 0.049 | 364 → 1,242 | ÷15 | ÷92 |
| double no-touch (1 %) | −1.667 | **−1.416** | 0.083 → 0.015 | −0.252 ± 0.016 | 183 → 281 | ÷20 | ÷49 |
| double no-touch (0.5 %, the site's) | −1.494 | **−1.416** | 0.101 → 0.015 | −0.078 ± 0.019 | 183 → 281 | ÷31 | ÷82 |

- *Adopted for the adjoint, opt-in.* Every gain is above the threshold of 3 set before measuring.
- *Not adopted for the price.* Variance ÷2.0 to 2.7 for 2.3 to 3.9 times the time: 0.69 to 0.90 of today's efficiency.
- *What is unbiased.* The value, whatever the nodes, the tolerance or a missed root (tested on a leverage steep enough to miss some). The delta, but for a missed root's jump: 1 in 262,144 paths on the no-touch, none on the two others. It does not see the jumps of the leverage's slope at its strike nodes, which the step reads and no pathwise derivative of this model sees: against bumps of the preintegrated price, at most 0.3 % of delta.
- *Against #747's criteria.* The hard script's integral to 1e-8 (1e-4 with a bent leverage, the reference's own limit), prices, the adjoint against bumps at 1e-4, delta's kurtosis below 50 on six products: met. Not met: the kurtosis on an autocall (95), as under Heston; the cost on the up-and-out (3.4 times the smoothed adjoint).
- *Limits.* On a leverage far steeper than SPY's the up-and-out's delta has a heavy tail (3.6 ± 3.2 where a bump gives 0.43). v0, κ, θ, ξ, ρ: checked above Feller only (#311). The page runs SLV on the GPU (generated kernels, below): these times say nothing of the page's. The adjoint over tangent does not compile for this model; the bump of the adjoint runs.

Outputs: `benchmarks/results/2026-12-27-747-slv-preintegration.txt`. Run again: `qm_slv_numerical_smoothing library benchmarks/data/slv_spy_2026-12-04.txt reps=6`. Tests: `PreintegrationSlv.*`.

### The generated kernels: Black-Scholes and Heston (2026-12-28)

**Status: done, opt-in, read by nothing on the site.**

The page prices Heston on the GPU, where the kernels come from the script's IR (WP 27). The preintegration is written as one more path program in that IR (`scripting/ir_preintegration.hpp`), so its tangent and adjoint come from the transformations every script takes, and `script_jit_kernel.cu` does not change.

- *One forward pass.* The CPU takes the draws' own y out of the path first, which reads the whole path before its first date. Here ln S(t) = X(t) + c(t) (y − w(T)), with X the log-spot the draws give and w(t) the draws' y so far. A level's root is w(T) + (ln L − X) / c: a barrier side is a running minimum (maximum below) of the second term, and w(T) is added at the end.
- *The state* is c, w, one running limit for each side of a knock-out set, and (X, c) of the dates whose spot a payment reads: 8 numbers for a digital, 17 for the phoenix, whatever the number of monitoring dates.
- *The integral* runs on steps added after the last date, with no draw and no time passing: one per piece between two roots, each finding the next root, running the script on the piece's two nodes and adding the closed form.
- *The nodes and w(T) are held fixed* in the derivatives, as the CPU's tape holds them: one new operation of the IR, `Hold`, a copy with derivative 0.
- *What stays on the CPU, with the reason in the diagnostics:* payoffs that need quadrature nodes (a power, `variance-swap`, `volatility-swap`), jumps, rough Bergomi (it has a GPU kernel since #983, for the path's own payoff only: with the flag on, the CPU runs). With `QM_SCRIPT_JIT=0` too: the interpreter would price the path's own payoff. SLV's price is the exception: the flag does nothing there, and it runs on the GPU as without it.
- *Checked on the CPU.* Twelve scripts (seven of the library), 300 paths: the value is the Preintegrator's to 1e-11 under Black-Scholes, Heston Euler and QE; every risk's adjoint and tangent the tape's to 1e-8 of the largest path's. On a forward curve the engine's run gives the tape's risks to 1e-10, pillars included. `simulate_script_aad_ir` takes the route too: before, it ignored the flag.
- *Compiled without a card* (`QM_KERNEL_COMPILE_ONLY=sm_70`, CUDA 12.4): price, tangent and adjoint of the twelve scripts, 1.5 to 10 s each, three at a time on 4 cores. The phoenix took 7.3 s (price), 3.6 s (tangent), 8.3 s (adjoint), against 4.8, 2.0 and 4.3 s for its plain payoff compiled alone.

**On a card** (V100, commit 4da48da3). The whole GPU suite passed, 194 tests, `GpuPreintegrationTest.*` among them: the CPU's prices to 1e-12, the tape's risks to 1e-10 of the largest. `qm_preintegration_bench gpu-time`, 262,144 paths, one card, SPY's Heston fit, the fastest of 5 runs, ms a run:

| Product | Greeks: site | preintegrated, tangent | preintegrated, adjoint | Price: site | preintegrated |
|---|---|---|---|---|---|
| athena | 20.80 | 23.42 | **19.83** | 19.41 | 20.29 |
| bonus certificate (part) | 29.80 | 33.59 | **27.57** | 41.60 | 24.83 |
| digital call | 6.26 | 6.78 | **5.48** | 6.38 | 6.04 |
| digital put | 6.25 | 6.69 | **5.62** | 6.37 | 6.20 |
| double knock-out call | 35.26 | 60.39 | **32.68** | 41.65 | 25.43 |
| double no-touch | 17.75 | 15.59 | **14.80** | 20.84 | 12.01 |
| down-and-in put (part) | 30.41 | 33.68 | **27.65** | 41.66 | 24.83 |
| phoenix | 13.67 | 47.21 | **20.73** | 13.83 | 16.12 |
| reverse convertible | 6.28 | 7.64 | **6.01** | 6.20 | 7.15 |
| shark fin (part) | 30.18 | 33.85 | **27.94** | 39.69 | 24.84 |
| up-and-out call | 30.37 | 33.45 | **27.67** | 41.44 | 24.60 |

- *The adjoint, not the tangent*, for a preintegrated payoff under Heston: faster on all eleven. The greeks then cost 0.83 to 0.96 of the site's smoothed run, but 1.52 on the phoenix, whose variance on delta falls by 5.1 (÷3.4 at equal time). A first run, at 9937828e with a CPU job beside, gave the same ranking (0.80 to 0.97, and 1.55); the two double barriers took 1.4 to 1.7 times longer there, on both routes. Black-Scholes keeps the tangent: not timed. A kernel that fails to compile sends an `auto` run to the CPU, which preintegrates too (#983).
- *The same numbers as the CPU's second lot* (`gpu`, 16 paired seeds) for the price, spot, rate and gamma, to a unit of the last digit shown. Two exceptions: the double no-touch, whose width went from 1 % to 0.5 % since, and the phoenix, which that lot refused.
- *The paired gaps come from the site's smoothed route.* On the Euler prices, the digital and the athena they are the width's bias: they go with the width (CPU, 16 seeds, site less preintegrated):

| Product, figure | the site's width | half | a quarter |
|---|---|---|---|
| digital call, Euler price | −0.205 ± 0.037 | −0.019 ± 0.039 | +0.027 ± 0.040 |
| digital call, rate | +2.13 ± 0.60 | −0.35 ± 0.83 | −0.17 ± 1.06 |
| athena, rate | −16.0 ± 2.5 | −1.6 ± 2.8 | +2.1 ± 3.5 |
| double no-touch, Euler price | −0.368 ± 0.029 | −0.118 ± 0.030 | −0.031 ± 0.032 |
| double knock-out call, Euler price | −0.0462 ± 0.0041 | −0.0140 ± 0.0041 | −0.0008 ± 0.0042 |
| up-and-out call, Euler price | −0.0433 ± 0.0045 | −0.0125 ± 0.0046 | +0.0003 ± 0.0046 |

- *The knock-outs' delta* does not shrink clearly with the width (up-and-out call: −0.0069 ± 0.0017 at the site's, −0.0051 ± 0.0014 at half, −0.0043 ± 0.0019 at a quarter, 16, 80 and 80 seeds). The gap is still the site's: the unsmoothed script's delta by a bump of ±1 %, less the preintegrated price's by the same bump, is −0.0002 ± 0.0006 (80 other seeds; the reviewer's own check: 0.0006 ± 0.0007, and 0.0006 ± 0.0008 on the double knock-out call, 20 seeds). Whether what is left on the site's side is the width's bias or a heavy tail is not settled (issue #1009).
- *v0, κ, θ, ξ (up to 1e14)* are the raw pathwise risks below Feller (0.13 here), whose variance is infinite (#311): the model's kink at v = 0, on both routes. ρ's too on the site's route, whose variance draw mixes ρ in; the preintegrated one draws the variance alone. The Pricing page never shows them: below Feller the binding replaces the five by bumps on common draws, or withholds them.

Outputs: `benchmarks/results/2026-12-28-747-preintegration-gpu.txt`. Run again: `qm_preintegration_bench gpu api/app/product_library 65536 16` and `gpu-time api/app/product_library 262144 5`. Tests: `GpuPreintegrationTest.*`; on the CPU, `PreintegrationIr.*`.

### The generated kernels: SLV's risks (2026-12-29)

**Status: done, opt-in, read by nothing on the site.**

The page runs SLV on the GPU. There ln S is not affine in the draws' own y, so another y is another path. The path program (`scripting/ir_preintegration.hpp`, "on a line") runs the same draws several times, one spot at a time, and stores nothing between two passes but the roots and the spots read there:

1. the draws' own path, for the hard payoff there; the path at y = 0, whose tangent gives a first guess of every root;
2. per root, three plain walks, each followed by a Newton step kept between the paths already run on either side of the level;
3. per root, the path there, differentiated: one more Newton step gives the root and its derivative;
4. where the payoff moves between the roots, the draws' own path again, differentiated.

Between two roots ln S is the chord of their paths, beyond the last one the tangent. The integral of that function is the affine case's closed form, and the sample adds the hard payoff at the draws' own y less the function there: no path is run between the roots, where the CPU runs two nodes and one draw a piece.

- *The adjoint only.* The tangent would need a run per grid point, and the price gains nothing (above).
- *Memory.* The backward sweep stops at the first differentiated pass, and a date saves only the slots its block writes (`qm_event_saves`). The other scripts save what they did.
- *Checked on the CPU*, `qm_slv_numerical_smoothing program`, SPY of 2026-12-04, daily monitoring, steps of 1/504, 20 seeds of 2,048 paths, the program less the tape on the same draws:

| Product | Price | the gap | Delta for 1 % | the gap | rho (correlation): the gap | the whole leverage: the gap |
|---|---|---|---|---|---|---|
| digital | 64.59 ± 0.13 | 0.0000 ± 0.0000 | 1.6748 ± 0.0114 | −0.0001 ± 0.0001 | 0.002 ± 0.002 | −0.001 ± 0.000 |
| up-and-out | 57.06 ± 0.18 | 0.008 ± 0.039 | 3.1360 ± 0.0203 | −0.0097 ± 0.0057 | 0.01 ± 0.19 | −0.02 ± 0.06 |
| double no-touch | 64.15 ± 0.14 | 0.003 ± 0.004 | −1.4126 ± 0.0225 | 0.0002 ± 0.0003 | −0.007 ± 0.007 | 0.002 ± 0.001 |
| autocall | 97.353 ± 0.047 | 0.000 ± 0.003 | 0.2352 ± 0.0031 | 0.0003 ± 0.0003 | −0.00 ± 0.02 | −0.00 ± 0.01 |

- *The kernel's own loop* (`qm_drive` and the generated blocks), compiled for the CPU by a throwaway harness on the test's four products, 300 paths each: the host adjoint's value to the bit and its risks to 1e-13, the checkpoints and the trail filled exactly to the sizes the host computes.
- *Card against CPU.* The first run on a card (2026-12-29, 4,096 paths, the tests' market, Feller ratio 0.13) gave v0's risk 5e-10 from the CPU's and theta's 2.6e-10 (relative), above the 1e-10 the suite asks. It is the paths that part near v = 0 (#894): one ulp on v0 on the CPU alone moves the same risks by 5e-10 and 1.8e-10, and by less than 1e-12 at Feller's limit; the kernel's loop on the CPU, equal to the program without fused multiply-adds, parts in the same way with them. The GPU test asks for the rounding at Feller's limit and a thousandth of the errors below it.
- *A rounding's choice, removed.* The second run on a card left one figure above 1e-10, by 1 %: v0's risk of the autocall on the steep leverage. One path of 4,096 made all of it, and one ulp on any of many exp, log or erfc of its walks reproduces the gap on the CPU (5.84e-9, the card's 5.85e-9). Two knock-out sets share a level; each lane walks to the same root, the lower of the two was kept, and a rounding decided which: same root to 1e-13, derivatives apart by the walks' own error. Roots of nested sets closer than 1e-9 are now the first walk's. With 16 random draws of such ulps the mean gap is 1e-13; SPY's figures did not move.
- *On a card* (one V100, commit 7f015334, 65,536 Sobol points, 8 seeds, warm kernels, best time of the 8). Greeks run: every risk; delta for 1 % of the spot, against the thresholds smoothed over the site's width:

| Product (width) | Delta: smoothed | preintegrated | One run's error | ms | Variance × time |
|---|---|---|---|---|---|
| digital (3 %) | 1.669 ± 0.004 | 1.660 ± 0.003 | 0.0197 → 0.0062 | 153 → 192 | ÷8.1 |
| up-and-out (1 %) | 3.018 ± 0.030 | 3.089 ± 0.003 | 0.0917 → 0.0130 | 163 → 323 | ÷25 |
| double no-touch (0.5 %) | −1.496 ± 0.017 | −1.416 ± 0.002 | 0.1000 → 0.0154 | 152 → 218 | ÷29 |
| autocall (1 %) | 0.238 ± 0.003 | 0.231 ± 0.001 | 0.0067 → 0.0017 | 157 → 311 | ÷8.0 |

- *The two deltas of the no-touch differ by the width's bias.* The hard price's central difference, with neither smoothing nor preintegration (`bump`, CPU, 24 seeds of 65,536 points): −1.400 ± 0.018 at ±0.5 % of the spot (−1.437 ± 0.011 at ±1 %, which holds more of the curvature). The preintegrated delta is within one error of it, the smoothed one 0.10 away, over 5 errors: the 0.08 the CPU's adjoint had shown (§ SLV: the adjoint). It is below one page run's error (0.10). The up-and-out: 3.099 ± 0.016 at ±0.5 % (16 seeds), against 3.089 and 3.018.
- *What two independent reviews found, corrected here.* All on leverages far steeper than SPY's. The price was off by up to 5 %: the sample subtracted the script on the chord at the draws' y, not the function integrated. The roots were searched from the draws' own y, which made the function depend on it. A level that no path reaches could be passed by the tangent, a jump the payoff does not have: delta was 9 to 30 % off on a barrier at 150 there; the nodes beyond the last root now stay near it. And an uncapped payoff runs on the line beyond its last root, up to 6 standard deviations from the draws: with its slope bounded at 1, the standard error of a call's delta was 100 times the tape's with volatilities doubled. The bound is now 0.25, about SPY's one-year slope, where the payoff moves between its roots (a constant one cannot explode, and its indicators need the slope): 8 to 10 times there, 3 times on the tests' steep leverage, and the table above did not move.
- *Limits.* At most 8 levels (a double barrier with a strike takes 3).
  - *A barrier within 1 % of the spot, monitored every week* (100.01, 100.5, 101; the tests' mild leverage): price and delta agree with the tape's to 0.2 %, but the rate's risk is 1 to 2 % off, the correlation's 5 to 25 % (it is small there) and the whole leverage's 5 % at 100.01 to 13 % at 100.5, and more at 101 where it is nearly nil. Eight walks instead of three do not remove it: its cause is not the Newton steps alone, and is not known.
  - *On the tests' steep leverage* the correlation's risk is 1 % off on a digital and 3 to 5 % on two successive down barriers with rebates, delta 0.1 %; with volatilities tripled and quarterly steps the correlation's is wrong altogether and delta 2 % off. An uncapped call's risks are noisier than the tape's there.

Outputs: `benchmarks/results/2026-12-29-747-slv-program.txt`, `2026-12-29-747-slv-card.txt`. Run again: `qm_slv_numerical_smoothing program benchmarks/data/slv_spy_2026-12-04.txt reps=20 paths=2048`; on a card, `qm_slv_numerical_smoothing gpu benchmarks/data/slv_spy_2026-12-04.txt reps=8 paths=65536`; the bumps, `bump ... paths=65536 reps=6 only=no-touch seed=1` (then 101, 201, 301). Tests: `PreintegrationSlvIr.*`; on a card, `GpuPreintegrationTest.Slv*`.

### The site: ten products on, chosen by the maintainer (2026-12-29)

**Status: on for ten products under Heston and four of them under SLV, the choice the maintainer made on the table below on 2026-12-29. Turning another on changes the figures the site shows for it and is another decision.**

`price_script(preintegration=True)` takes an adjoint run that integrates the thresholds, or raises `PreintegrationRefused` before any simulation (`preintegrated_risks_refusal`): a refused script would otherwise have the hard payoff's greeks, which miss the jumps, or leave the card for the CPU's tape. In the library, `# greeks-preintegrated: heston, slv` in a product's header names the models under which its second, smoothed greeks run is replaced (`pricing_service._preintegrated_greeks`). The price keeps its run and does not move. A term sheet the engine refuses is smoothed as before: more levels than it takes, or levels not known today, as in every product that starts later. The kernel warm-up builds those kernels for the products that have the line, on the knock-out part of a product priced as parts.

**Before and after, product by product.** `qm_smoothing_width_sv_bench pre=1 device=gpu`: one V100, SPY of 2026-12-04, the page's 50,000 paths, 504 steps a year, seeds 1 to 16; "error" is one run's, as displayed. The reference is the central difference, ±1 % of the spot, of the price with no smoothing. "Net" is delta's variance × the adjoint run's time, smoothed over preintegrated; the bumped prices behind the variance risks and gamma's two runs come on top of both. Delta is for 1 % of the initial level.

| Product | Model | Reference | Smoothed (the site) | Preintegrated | ms | Net |
|---|---|---|---|---|---|---|
| digital call | Heston | 1.671 ± 0.003 | 1.669, error 0.019 | 1.664, error 0.006 | 13 → 13 | ×11 |
| up-and-out call | Heston | 3.178 ± 0.004 | 3.098, error 0.087 | 3.190, error 0.012 | 20 → 21 | ×47 |
| double barrier call | Heston | 3.229 ± 0.005 | 3.144, error 0.089 | 3.240, error 0.013 | 19 → 23 | ×41 |
| double no-touch | Heston | −1.394 ± 0.004 | −1.465, error 0.098 | −1.364, error 0.014 | 14 → 11 | ×66 |
| shark fin (part) | Heston | 3.082 ± 0.006 | 3.059, error 0.16 | 3.102, error 0.015 | 20 → 23 | ×94 |
| bonus certificate (part) | Heston | −5.290 ± 0.004 | −5.304, error 0.11 | −5.294, error 0.018 | 20 → 22 | ×32 |
| down-and-in put (part) | Heston | 0.6456 ± 0.0022 | 0.6446, error 0.037 | 0.6469, error 0.0055 | 19 → 21 | ×42 |
| phoenix | Heston | 0.351 ± 0.007 | 0.337, error 0.061 | 0.349, error 0.023 | 27 → 37 | ×5.2 |
| athena | Heston | 2.370 ± 0.010 | 2.368, error 0.033 | 2.374, error 0.020 | 40 → 47 | ×2.3 |
| up-and-out call | SLV | 3.124 ± 0.007 | 3.043, error 0.081 | 3.136, error 0.013 | 201 → 351 | ×22 |
| double barrier call | SLV | 3.177 ± 0.006 | 3.097, error 0.079 | 3.186, error 0.014 | 205 → 510 | ×12 |
| double no-touch | SLV | −1.472 ± 0.004 | −1.524, error 0.097 | −1.428, error 0.015 | 182 → 249 | ×30 |
| shark fin (part) | SLV | 2.936 ± 0.005 | 2.951, error 0.17 | 2.974, error 0.017 | 191 → 346 | ×55 |
| digital call | SLV | 1.671 ± 0.004 | 1.677, error 0.018 | 1.668, error 0.006 | 199 → 246 | ×7.4 |
| phoenix | SLV | 0.423 ± 0.008 | 0.392, error 0.062 | 0.405, error 0.024 | 212 → 2,163 | ×0.66 |
| athena | SLV | 2.416 ± 0.013 | 2.431, error 0.036 | 2.438, error 0.022 | 262 → 1,534 | ×0.48 |

The digital put is the call's mirror. Heston's times are indicative: the card also served another project.

- *The gaps to the reference are its own bias.* The preintegrated delta is 5 to 8 errors from the reference on the double no-touch, 3 to 6 on the shark fin. A central difference of width h is the average of delta over s0 ± h, not delta at s0. Averaged that way (`mean d.`, Simpson's rule on the preintegrated delta at s0 and s0 ± 1 %, CPU, 8 seeds, same market and paths), it moves by −0.018 on the no-touch and −0.014 on the shark fin under Heston, by −0.035 on the no-touch under SLV. Added to the table's figures that leaves −1.382 against −1.394, 3.088 against 3.082 and −1.462 against −1.472: 1 to 2 errors (these CPU shifts: `2026-12-29-747-site-mean-delta.txt`). A finer reference under SLV (V100, 32 seeds of 1,048,576 paths) closes the gap as h² does:

| Product, SLV | h = 1 % | 0.5 % | 0.25 % | Preintegrated | Smoothed |
|---|---|---|---|---|---|
| double no-touch | −1.464 ± 0.002 | −1.439 ± 0.003 | −1.434 ± 0.004 | −1.428 | −1.524 |
| shark fin (part) | 2.941 ± 0.002 | 2.958 ± 0.003 | 2.963 ± 0.004 | 2.974 | 2.951 |
| up-and-out call | 3.114 ± 0.002 | 3.126 ± 0.002 | 3.128 ± 0.003 | 3.136 | 3.043 |
| double barrier call | 3.166 ± 0.002 | 3.178 ± 0.002 | 3.180 ± 0.003 | 3.186 | 3.097 |

  At 0.25 % the preintegrated delta is 1.1 to 2.2 errors away, always on the same side: a bias of at most 0.4 % of delta is not excluded. The smoothed one is 2.6 % (up-and-out, double barrier) and 6.3 % (no-touch) off, by the width; on the shark fin its noise hides any bias. The reference's gamma is too noisy below h = 1 %. At 1 % the smoothed gamma is 17 to 19 % off on the up-and-out and the double barrier call (over 3 errors) and the preintegrated one about 3 % (2 errors), a gap that includes the bumps' own biases, not the same for the three.
- *The risks to the variance parameters* (v0, κ, θ, ξ, ρ, bumped prices below Feller) gain under Heston, where the bumped prices are preintegrated too: variance ÷2 to 16. Under SLV they are prices of the script with no smoothing: the noise of the knock-outs' is unchanged (0.9 to 1.4), the digital's variance rises 1.3 to 2.4 times and the athena's 1.5 to 3.8.
- *Turned on.* Heston: the ten products above, digital put included. SLV, the model `auto` picks for barriers: the four knock-outs. The price keeps its run; delta, rho and the other risks of the adjoint run change. `test_the_engine_takes_what_the_library_turns_on` prices each pair: a refusal would be silent. The Heston validation file, which holds the site's down-and-in put against exact prices by finite differences, was run again: delta −161.7 ± 0.8 a run for −161.5 exact, against −160.0 ± 6.1 smoothed (per 1,000, four seeds).
- *Stay smoothed.* Under SLV the phoenix and the athena (slower than what they gain), and the digitals (delta gains, the five variance risks lose; `auto` does not price them under SLV). Reverse convertible: one run for price and greeks, nothing to replace. Refused by the planner under both models: accumulator, barrier reverse convertible, corridor variance swap, ladder, one-touch, range accrual, twin-win; under SLV also the bonus certificate and the down-and-in put, priced there as one script with a comparison on every date.

Outputs: `benchmarks/results/2026-12-29-747-site-{heston,slv,slv-reference}.txt`. Tests: `api/tests/test_preintegrated_greeks.py`, `PreintegrationSlv.TheRefusal*`, `GpuPreintegrationTest.SlvGamma*`; the 7 tests of `GpuPreintegrationTest` passed on one V100 at 8c23c533.

