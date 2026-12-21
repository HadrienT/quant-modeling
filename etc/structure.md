# Layout of the C++ library

Where each kind of code goes. Headers are in `include/quantModeling/`, sources in
`src/`, under the same path: `include/quantModeling/market/svi.hpp` goes with
`src/market/svi.cpp`. The split between **payoff**, **model**, **numerical method** and
**orchestration** is the rule to preserve: no engine branches on a product type, no
instrument reads market data.

| Directory | What goes in it |
|---|---|
| `core/` | Base types, dates and periods, time grids, results and their diagnostics |
| `market/` | Market objects built from quotes: curves and their bootstrap, conventions, calendars, volatility surfaces (SVI, eSSVI, Dupire). The calibrations of the models to them too, their shared tools in `market/calibration/` |
| `instruments/` | Payoffs and terms, by asset class: `equity/`, `rates/`, `credit/`, `fx/`, `commodity/`; `scripted_product.hpp` for a product written in the script language |
| `models/` | Dynamics, by asset class, and `hybrid/` for the joint ones; `device_model.hpp` is a model as the GPU reads it |
| `engines/analytic/` | Closed forms and semi-analytic methods |
| `engines/tree/` | Lattices |
| `engines/pde/` | Finite differences; grids, schemes and solvers in `engines/pde/core/` |
| `engines/mc/` | Monte Carlo: pricing, RQMC, multilevel, early exercise |
| `engines/xva/` | Exposure of a netting set: the simulation, the future value of each trade, the sensitivities |
| `pricers/` | Orchestration: `registry.cpp` maps (instrument, model, engine) to a pricer, `adapters/` holds one file per product family |
| `scripting/` | The payoff language: lexer, parser, visitors, bytecode, evaluators, IR and its CUDA code. The role of each execution path: `bytecode-aad-gpu-ordre-2.md` |
| `aad/` | Adjoint differentiation on the CPU tape, and the tangent numbers |
| `gpu/` | The CUDA backend. A header here compiles without CUDA; `src/gpu/cpu_only.cpp` answers for it in a CPU build |
| `risk/` | What is computed from an exposure: metrics, collateral, margin, xVA integrals; the regulatory formulas in `risk/regulatory/` |
| `ml/` | Evaluation of trained networks (set aside, WP 25) |
| `utils/` | Tools that know nothing of finance: random numbers, Sobol, Brownian bridge, statistics, thread pool, special functions |
| `src/utils/data/`, `src/risk/simm_parameters/` | Data: generated tables and published parameters, never edited by hand (`scripts/gen_*.py`) |

A source without a header of its name implements part of a neighbour's interface, split
for its size or its dependencies: `gpu/script_jit.cpp` for `gpu/script.hpp`,
`engines/xva/hull_white_bermudan_value.cpp` for `hull_white_future_value.hpp`.

Outside the library: `tests/` (GoogleTest, `tests/gpu/` for the card), `benchmarks/`,
`bindings/python/`, `api/`, `web/`.
