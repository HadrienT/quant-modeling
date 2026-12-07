---
name: hpc-finance
description: Use when writing, reviewing or optimizing performance-critical C++ or CUDA in quant-modeling (Monte-Carlo kernels, path generation, exposure/xVA engines, AAD, GPU backend in src/gpu/), or when the user asks for faster, optimized or "desk-grade" numerical code. Enforces measure → change one thing → prove the numbers did not move → record the gain.
---

# High-performance C++ / CUDA for quant-modeling

Fast code that changes a price is a bug. Every optimization here is judged on
two numbers: the **measured** speed-up and the **proof** that the results did
not move. A change with only one of them is not done.

## Non-negotiable rules

1. **Deterministic, not bit-identical across devices** (maintainer's decision,
   2026-11-16). One configuration -- the same build, device kind, number of
   threads or GPUs -- gives the same bits on every run: the API replays
   valuations for audit. Keep the logical-block reduction tree
   (`engines/mc/logical_blocks.hpp`, `src/gpu/logical_blocks.cuh`): fixed tree
   inside a block, partials folded **in block order** on the host, so the
   result does not depend on the number of threads, GPUs or launch sizes.
   Counter-based RNG (Philox: draw `j` of path `p` is a pure function of
   `(seed, p, j)`) or Sobol split by point index. Never `atomicAdd` on a double
   result. **CPU and GPU on the same draws need not agree to the bit**: prices
   within **1e-12 relative**, risks within **1e-10 relative**
   (`tests/support/cpu_gpu_tolerance.hpp`). FMA contraction, the device libm
   and reassociated sums are allowed where they pay.
2. **No `-ffast-math` / `--use_fast_math`**, no `__expf`-style intrinsics on
   pricing paths: they break NaN/Inf handling and lose precision beyond the
   tolerance above. Single precision only with a measured error budget and the
   maintainer's agreement. The V100 runs FP64 at half its FP32 rate: `double`
   is the default.
3. **Host and device share the math.** Payoff and model code is `QM_HOST_DEVICE`
   and written once (`engines/xva/exposure_program.hpp`, `engines/mc/*`); the GPU
   is tested against the CPU. Never fork a "GPU version" of a formula.
4. **The desk split holds.** Templates and compile-time flags are welcome in hot
   loops, but no engine branches on a product type and no instrument reads
   market data, whatever the speed-up.
5. **The GPU is shared** with the scripting assistant's LLM (~13–14 GB of each
   16 GB V100 are usually taken). Size launches from `free_memory()` (at most
   half), give memory back (`StackLimitRestore`, RAII device arrays), and treat
   `out of memory` as an expected, user-facing error.
6. **Ownership:** RAII for every device and host buffer (`DeviceArray`-style or
   `std::unique_ptr` with a deleter); no raw `cudaMalloc` whose `cudaFree` an
   exception can skip.
7. **The best existing library before our own code.** Before writing or
   keeping a component, look for the reference library (cuRAND, CUB, NVRTC,
   cuBLAS, Eigen, SLEEF, Boost.Math…) and run the checks of
   [libraries.md](libraries.md): features, CPU-only build and CPU = GPU,
   reproducibility, **measured** speed on our workload, deployment. Adopt it
   when it passes; when it only wins on speed, adopt its algorithm. Record the
   decision in libraries.md's table.
8. **NVIDIA's skills (`cccl`, `compute-sanitizer-diagnose-cuda-bugs`) are
   advice; these rules win.** Copied from NVIDIA/skills `75f335b`
   (2026-12-07). This host stays on **CUDA 12.x / CCCL 2.x**: CUDA 13 drops
   the V100 (Volta), so skip their CCCL 3.x material and never follow an
   "upgrade CUDA" suggestion. CUB/Thrust `run_to_run` determinism only holds
   for one launch configuration, which is weaker than rule 1: a CUB reduction
   never replaces the logical-block tree for a price or a risk, and any
   CUB/Thrust use on a pricing path goes through rule 7's checks first.

## The loop (every optimization, no shortcut)

The `cppdev` MCP server's `cuda_*` tools run each GPU step below and return a
short structured result instead of raw nvcc, nsys or ncu output. Load them with
`ToolSearch` (`select:mcp__cppdev__cuda_bench,...`) and pass `root` = this
repository's absolute path; they work on `build-cuda/`. They all run at
`nice -n 15`, and GPU runs from every session go one at a time (a host-wide
lock): a tool may wait for another session's run before it starts.

| Step | Tool | What it gives |
|---|---|---|
| build | `cuda_build` (`target`) | nvcc/ptxas/nvlink errors whole, the outermost template instantiation, at most 20 warnings |
| measure, prove | `cuda_bench` | median times, result values and risk dumps of the five GPU benchmarks below, compared to a saved run |
| where the time goes | `cuda_profile` (`binary`, `args`) | nsys: top kernels by GPU time, launches, transfers, CUDA API calls |
| why a kernel is slow | `cuda_kernel_metrics` (`binary`, `kernel`, `args`) | ncu on one launch: SM/memory throughput, occupancy and its limiter, compute/memory/latency-bound, ncu's rules by estimated gain |
| registers, spills | `cuda_resources` (`binary` or `source`) | per kernel: registers, register cap, stack, shared/local memory, blocks per SM allowed by registers; `source` recompiles one `.cu` for exact spills |
| tests a change affects | `cpp_affected` (`pr`) | `scripts/test_affected.py`'s selection, built and run: counts per step, every failed test in full, the log's path |
| tests | `cuda_test` (`filter`) | `ctest -L gpu -j1`: counts, GPU load, the whole output of failed tests only, `out_of_memory` flagged |
| memory, races | `cuda_sanitize` (`filter`, `tool`) | compute-sanitizer memcheck, racecheck, initcheck or synccheck on one test or a few (never the suite), findings by kernel and line |

Without the MCP server (no `.mcp.json`), run the same programs by hand: the
commands are in [cuda-patterns.md](cuda-patterns.md).

1. **Measure the baseline** on the real workload, and keep the output:
   - GPU: `cuda_bench` with `save_as: "<lot>-before"` runs `qm_gpu_bench`,
     `qm_gpu_vr_bench`, `qm_gpu_risk_bench` (GPU only, its risk vectors
     dumped), `qm_gpu_exposure_bench` and `qm_script_jit_bench`, about 1.5 min
     together; `benches` picks some of them. It refuses to time while a GPU
     stays busy, and `repeat: 2` checks that the results are the same bits run
     after run (rule 1). `qm_gpu_table_bench`, `qm_gpu_owen_bench` and
     `qm_gpu_rng_bench` (our generators against cuRAND) run by hand.
   - CPU: `quantModeling_bench` (google-benchmark, `cmake --preset release`),
     `build/qm_xva_aad_bench`. The `cppdev` MCP's `cpp_bench` compares a run
     against a reference.
   - Note the GPU memory in use: `cuda_bench` and `cuda_test` report each
     card's load and the processes holding memory on it.
2. **Find the bottleneck with a profiler, not by reading code.**
   `cuda_profile` first: which kernels take the GPU time, how many launches,
   how much goes to transfers. Then `cuda_kernel_metrics` on the kernel that
   dominates. Its `kernel` is a regex on the demangled name with template
   arguments as ncu prints them (`logical_block_kernel<.*VanillaPhilox`,
   `work<\(int\)1000>`), the names `cuda_profile` lists. It skips 4 launches
   (warm-up) by default: lower `launch_skip` for a kernel launched fewer times.
   It works on the run-time-compiled script kernels too (`qm_script_plain`).
   It returns the classification: memory-bound, latency-bound (low memory
   *and* compute throughput, warps stalled), or compute-bound, and what limits
   the occupancy. `cuda_resources` adds the registers, the register cap and the
   spills (`source: "src/gpu/script.cu"` for exact spill counts, ~10-60 s).
   The full `.nsys-rep` and `.ncu-rep` stay in `build-cuda/cppdev/reports/`
   for the Nsight GUIs. CPU: `perf stat` / `perf record`,
   `-fopt-info-vec-missed` for vectorization.
3. **Change one thing.** See [cuda-patterns.md](cuda-patterns.md) and
   [cpu-patterns.md](cpu-patterns.md) for what to try for each diagnosis.
4. **Prove nothing moved** — see [numerics.md](numerics.md) for tolerances:
   - same seed, same result: `cuda_bench` with `compare_to: "<lot>-before"`
     compares every printed result (17 digits) and every number of the risk
     dumps **exactly**, and lists each one that moved (`value_changes`,
     `dump_changes`), next to the timings and their regressions. A change of
     layout or launch keeps the bits; a change of arithmetic (FMA, a reordered
     sum, another libm) stays within the CPU/GPU tolerance of rule 1 and says
     so;
   - `cpp_affected` (`scripts/test_affected.py` as data: each step's counts,
     every failed test in full, the log's path) for the tests the change
     reaches, `pr: true` before the pull request (the whole CPU suite, and the
     whole GPU suite when the CUDA code changed); `cuda_test` for the GPU
     suite alone; `scripts/make_asan.sh` when host memory handling changed,
     `cuda_sanitize` (memcheck, then racecheck when shared memory or
     warp-level code changed) on the GPU tests of the code you touched;
   - `qmharness` MCP: `qm_run` before and after, then `qm_compare` (golden
     prices, cross-engine, invariants, convergence slope, greeks, determinism).
5. **Re-profile** to confirm the diagnosis changed as predicted (e.g. excessive
   sectors gone): `cuda_kernel_metrics` again, `cuda_resources` with
   `compare_to` (registers, spills, cap and occupancy changes flagged). Then
   **record the gain** in the commit message and in a code
   comment near the change: workload, before → after, device, date.
6. **At the end of a lot, rerun the whole matrix**
   (`.venv/bin/python benchmarks/perf_matrix.py`, ~10 min, nothing else
   running) and compare every column with the last stored run in
   `benchmarks/results/`, not only the route the lot worked on: between
   2026-11-11 and 2026-11-13 the CPU PCG32 route lost 9 to 22 % over two lots
   that never touched it on purpose (WP 26 §11), and no bench of those lots
   looked at it.

GPU tests that fail with `out of memory` while the LLM is loaded are an
environment limit, not a regression (`cuda_test` flags them `out_of_memory`):
check the failing test does not depend on the changed files
(`/usr/bin/ninja -C build-cuda -t deps <object>`: the build tree's own ninja,
issue #439), and say so explicitly.

## What already works here (keep it)

- Deterministic logical-block reduction: the same bits on one or two V100s.
- Warp reduction with `__shfl_down_sync`, `__launch_bounds__(256)`.
- Option flags (call/put, antithetic, importance sampling) as template
  parameters: no runtime branch inside the kernel (`src/gpu/vanilla_bs.cu`).
- Date-major per-path scratch through `Strided<T>` (`core/strided.hpp`) in
  `src/gpu/exposure.cu`: the netting kernel went from 161.6 ms to 59.1 ms a
  launch (1 M paths: 1.31 s → 0.52 s on one V100), identical CVA bits.

## Known open leads (measure before starting)

- `src/gpu/script.cu`: dual numbers in local memory (~13 KB per thread) —
  occupancy and local-memory traffic; the OOM failures of `GpuRisksTest` when
  the LLM is loaded come from the same stack.
- Exposure cube to the host (`cube_kernel`): outputs are still path-major for
  the host cube; synchronous pageable `cudaMemcpy`, no overlap with compute.
- Per-request `cudaMalloc`/`cudaFree`: done for the scripts and the shared
  reduction (`detail::device_alloc`, CUDA's stream-ordered pool, WP 26 §18,
  #330); `src/gpu/exposure.cu`, `rng.cu` and `paths.cu` still allocate
  directly. Use `device_alloc`/`device_free` in new GPU code.
- `src/gpu/rng.cu`, `src/gpu/paths.cu`: raw `cudaMalloc` without RAII.
