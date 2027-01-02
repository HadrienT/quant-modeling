cmake_minimum_required(VERSION 3.20)

project(quantModeling
    VERSION 0.1
    LANGUAGES CXX
)

# ---- Build options ----
option(QM_BUILD_CLI "Build CLI executable" OFF)
option(QM_BUILD_TESTS "Build unit tests (GoogleTest)" OFF)
option(QM_BUILD_PYTHON "Build Python bindings (pybind11)" OFF)
option(QM_BUILD_BENCHMARKS "Build benchmarks (google-benchmark)" OFF)
option(QM_NATIVE_ARCH "Optimize for the host CPU (-march=native)" OFF)
option(QM_ENABLE_CUDA "Build the CUDA Monte-Carlo backend (blueprint/wp/19-gpu.md)" OFF)

# Link with mold when it is installed (the server: `apt install mold`). GNU ld
# links on one core: about 9 s for the Python module, as much for each test
# executable, after every change. Without mold nothing changes -- the CI and
# the production image keep GNU ld. QM_USE_MOLD=OFF forces GNU ld.
option(QM_USE_MOLD "Link with mold when it is installed" ON)
# CI turns it on (#541): a warning in the project's own C++ fails the build.
# Third-party headers come in as system includes, so they cannot trip it.
option(QM_WARNINGS_AS_ERRORS "Treat compiler warnings in the project's C++ as errors" OFF)
if(QM_USE_MOLD AND NOT DEFINED CMAKE_LINKER_TYPE)
  find_program(QM_MOLD_PROGRAM mold)
  if(QM_MOLD_PROGRAM)
    set(CMAKE_LINKER_TYPE MOLD)
    message(STATUS "Linking with mold (${QM_MOLD_PROGRAM})")
  endif()
endif()

# ---- Global Options  ----
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ---- Main library ----
add_library(quantModeling)

set_target_properties(quantModeling PROPERTIES
  POSITION_INDEPENDENT_CODE ON
)

target_sources(quantModeling
    PRIVATE
        src/aad/tape.cpp
        src/gpu/kernel_log.cpp
        src/aad/number.cpp
        src/utils/stats.cpp
        src/utils/special_functions.cpp
        src/engines/analytic/lets_be_rational.cpp
        src/utils/data/sobol_directions.cpp
        src/utils/brownian_pca.cpp
        src/core/date.cpp
        src/core/period.cpp
        src/core/timegrid.cpp
        src/scripting/token.cpp
        src/scripting/script_error.cpp
        src/scripting/lexer.cpp
        src/scripting/parser.cpp
        src/scripting/domain.cpp
        src/scripting/exercise.cpp
        src/scripting/ir.cpp
        src/scripting/ir_cuda.cpp
        src/scripting/ir_path.cpp
        src/scripting/ir_preintegration.cpp
        src/scripting/ir_ad.cpp
        src/market/conventions.cpp
        src/market/calendars.cpp
        src/market/schedule.cpp
        src/engines/base.cpp
        src/engines/analytic/barrier.cpp
        src/engines/analytic/discrete_barrier.cpp
        src/engines/analytic/black_scholes.cpp
        src/engines/analytic/american_alo.cpp
        src/engines/analytic/asian.cpp
        src/engines/analytic/curve_closed_forms.cpp
        src/engines/analytic/future.cpp
        src/engines/analytic/bond_yield.cpp
        src/engines/analytic/bonds.cpp
        src/engines/mc/black_scholes.cpp
        src/engines/tree/binomial.cpp
        src/engines/tree/trinomial.cpp
        src/engines/pde/core/adjoint.cpp
        src/engines/pde/core/events.cpp
        src/engines/pde/core/grid.cpp
        src/engines/pde/core/lcp.cpp
        src/engines/pde/core/operator_1d.cpp
        src/engines/pde/core/payoff.cpp
        src/engines/pde/core/time_stepping.cpp
        src/engines/pde/pde_model_1d.cpp
        src/engines/pde/pde_solver_1d.cpp
        src/engines/pde/pde_solver_2d.cpp
        src/engines/pde/pde_engine_1d.cpp
        src/engines/pde/asian_vecer.cpp
        src/engines/pde/pde_forward_1d.cpp
        src/engines/pde/pde_pricing.cpp
        src/market/discount_curve.cpp
        src/market/forward_curve.cpp
        src/market/curve_bootstrap.cpp
        src/market/credit_curve.cpp
        src/market/credit_bootstrap.cpp
        src/engines/analytic/cds.cpp
        src/instruments/credit/standard_cds.cpp
        src/instruments/rates/swap.cpp
        src/market/multi_curve_bootstrap.cpp
        src/engines/analytic/swap.cpp
        src/models/rates/hull_white_curve.cpp
        src/models/rates/cheyette.cpp
        src/models/rates/cheyette_sim_model.cpp
        src/models/rates/cheyette_sv.cpp
        src/models/rates/cheyette_sv_sim_model.cpp
        src/engines/analytic/cheyette_sv_swaption.cpp
        src/market/cheyette_sv_calibration.cpp
        src/engines/mc/swaption_lsm.cpp
        src/models/rates/cross_currency_hull_white.cpp
        src/models/rates/smile_map.cpp
        src/models/rates/multi_asset_hull_white.cpp
        src/engines/analytic/hull_white_swaption.cpp
        src/market/hull_white_calibration.cpp
        src/models/credit/merton_structural.cpp
        src/models/commodity/schwartz_smith.cpp
        src/risk/exposure_metrics.cpp
        src/risk/xva.cpp
        src/risk/exposure_paths.cpp
        src/risk/collateral.cpp
        src/risk/funding.cpp
        src/risk/collateral_choice.cpp
        src/risk/initial_margin.cpp
        src/risk/initial_margin_fit.cpp
        src/risk/capital.cpp
        src/risk/cva_hedges.cpp
        src/risk/leverage.cpp
        src/risk/wrong_way_risk.cpp
        src/risk/simm.cpp
        src/risk/simm_parameters.cpp
        src/risk/simm_portfolio.cpp
        src/risk/xva_report.cpp
        src/market/historical_rate_dynamics.cpp
        src/engines/xva/hull_white_future_value.cpp
        src/engines/xva/hull_white_bermudan_value.cpp
        src/engines/xva/bermudan_nodes.cpp
        src/engines/xva/bermudan_sensitivities.cpp
        src/engines/xva/script_sensitivities.cpp
        src/engines/xva/regression_future_value.cpp
        src/engines/xva/pilot_targets.cpp
        src/engines/xva/script_future_value.cpp
        src/utils/bucketed_regression.cpp
        src/ml/mlp.cpp
        src/engines/xva/exercise_dual.cpp
        src/engines/xva/regression_certificate.cpp
        src/engines/xva/exposure_engine.cpp
        src/engines/xva/netting_set_report.cpp
        src/engines/xva/cross_currency_basis_swap.cpp
        src/engines/xva/cross_currency_exposure_engine.cpp
        src/engines/xva/cross_currency_xva_risks.cpp
        src/engines/xva/early_exercise_option.cpp
        src/engines/xva/spot_script_future_value.cpp
        src/engines/xva/path_adjustments.cpp
        src/engines/xva/xva_risks.cpp
        src/engines/xva/xva_market_risks.cpp
        src/risk/regulatory/frtb_drc.cpp
        src/risk/regulatory/frtb_look_through.cpp
        src/risk/regulatory/frtb_rrao.cpp
        src/risk/regulatory/frtb_sbm.cpp
        src/risk/regulatory/frtb_sbm_rules.cpp
        src/risk/regulatory/frtb_securitisation.cpp
        src/risk/regulatory/frtb_sensitivities.cpp
        src/risk/trade_risks.cpp
        src/risk/regulatory/sa_ccr.cpp
        src/risk/regulatory/irb.cpp
        src/risk/regulatory/ba_cva.cpp
        src/risk/regulatory/sa_cva.cpp
        src/risk/regulatory/im_schedule.cpp
        src/market/raw_vol_surface.cpp
        src/market/svi.cpp
        src/market/svi_calibration.cpp
        src/market/svi_surface.cpp
        src/market/andreasen_huge.cpp
        src/market/essvi.cpp
        src/market/essvi_superbucket.cpp
        src/market/dupire_from_svi.cpp
        src/market/vol_surface_pipeline.cpp
        src/market/sabr_calibration.cpp
        src/market/fx_conventions.cpp
        src/market/slv_calibration.cpp
        src/market/smile_factors.cpp
        src/market/smile_nodes.cpp
        src/market/slv_pde_calibration.cpp
        src/market/heston_calibration.cpp
        src/market/jump_calibration.cpp
        src/market/superbucket.cpp
        src/market/calibration/levenberg_marquardt.cpp
        src/models/equity/sabr.cpp
        src/engines/pde/sabr_pde.cpp
        src/engines/pde/sabr_pde_2d.cpp
        src/models/equity/heston.cpp
        src/engines/analytic/heston_cos.cpp
        src/engines/analytic/heston_hull_white_h1.cpp
        src/engines/analytic/heston_hull_white_exact.cpp
        src/engines/mc/heston_qe.cpp
        src/engines/mc/rough_bergomi_hybrid.cpp
        src/engines/mc/rough_bergomi_surface.cpp
        src/engines/mc/rough_kernel_factors.cpp
        src/market/rough_bergomi_calibration.cpp
        src/engines/mc/path_simulation.cpp
        src/engines/mc/path_distribution.cpp
        src/engines/mc/sabr_path_distribution.cpp
        src/engines/mc/script_engine.cpp
        src/engines/mc/variance_risks_crn.cpp
        src/models/rates/vasicek.cpp
        src/models/rates/gaussian_bond_option.cpp
        src/models/rates/cir.cpp
        src/models/rates/hull_white.cpp
        src/engines/analytic/short_rate.cpp
        src/engines/analytic/variance_swap.cpp
        src/engines/analytic/fx.cpp
        src/engines/analytic/commodity.cpp
        src/engines/analytic/schwartz_smith.cpp
        src/pricers/registry.cpp
        src/pricers/script_route.cpp
        src/pricers/book_valuation.cpp
        src/pricers/pnl_explain.cpp
        src/pricers/autocall_note.cpp
        src/pricers/adapters/equity_barrier.cpp
        src/pricers/adapters/equity_pde_lv.cpp
        src/pricers/adapters/equity_vanilla.cpp
        src/pricers/adapters/equity_quanto.cpp
        src/pricers/adapters/equity_vanilla_american.cpp
        src/pricers/adapters/equity_asian.cpp
        src/pricers/adapters/equity_future.cpp
        src/pricers/adapters/bonds.cpp
        src/pricers/adapters/rates_short_rate.cpp
        src/pricers/adapters/equity_vol_swap.cpp
        src/pricers/adapters/forward_sabr.cpp
        src/pricers/adapters/fx.cpp
        src/pricers/adapters/commodity.cpp
        src/pricers/adapters/commodity_schwartz_smith.cpp
        src/engines/analytic/digital.cpp
        src/engines/analytic/multi_asset.cpp
        src/pricers/adapters/equity_digital.cpp
        src/utils/thread_pool.cpp
)

# ---- CUDA backend (blueprint/wp/19-gpu.md §8) ----
# Off by default: the CI and the Docker image have no GPU and build exactly as
# before, with src/gpu/cpu_only.cpp answering "no device". On the server, use
# the `cuda` preset -- it sets the V100 architecture (sm_70) and g++-13 as
# nvcc's host compiler (CUDA 12.4 rejects gcc 14; CUDA 12.x is the last branch
# that supports the V100, so this pin stays).
if(QM_ENABLE_CUDA)
  if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
    set(CMAKE_CUDA_ARCHITECTURES 70)
  endif()
  enable_language(CUDA)
  find_package(CUDAToolkit REQUIRED)
  # nvcc's host compiler (g++-13) is not the one that links (the project's
  # g++): drop g++-13's library directory, or its older libstdc++ is linked
  # against objects built by the newer one.
  list(FILTER CMAKE_CUDA_IMPLICIT_LINK_DIRECTORIES EXCLUDE REGEX "/gcc/")
  set(CMAKE_CUDA_STANDARD 20)
  set(CMAKE_CUDA_STANDARD_REQUIRED ON)
  target_sources(quantModeling
      PRIVATE
          src/gpu/device.cu
          src/gpu/vanilla_bs.cu
          src/gpu/rng.cu
          src/gpu/paths.cu
          src/gpu/sabr.cu
          src/gpu/script.cu
          src/gpu/exposure.cu
          src/gpu/slv_calibration.cu
          src/gpu/pde_adi.cu
  )
  target_link_libraries(quantModeling PUBLIC CUDA::cudart_static)
  target_compile_options(quantModeling PRIVATE
    $<$<COMPILE_LANGUAGE:CUDA>:--expt-relaxed-constexpr -Xcompiler=-Wall>
  )

  # The script kernels never contract a multiply and an add into an FMA: with
  # contraction, the bits depend on how the optimiser sees the code, and a
  # compiled script (below) could not give the interpreter's bits
  # (blueprint/wp/26-performance.md §5, P1b; measured on Heston).
  set_source_files_properties(src/gpu/script.cu PROPERTIES COMPILE_OPTIONS --fmad=false)

  # Scripts compiled at run time (blueprint/wp/26-performance.md §5, lot P1b).
  # script_jit_kernel.cu is the script kernel with the events left external:
  # nvcc compiles it to LTO-IR, embedded here; at run time NVRTC compiles a
  # script's events and nvJitLink links both. Unlike the interpreter
  # (script.cu, above), the compiled kernels contract multiplies and adds into
  # FMAs (lead 6 of issue #419): since 2026-11-16 the GPU agrees with the CPU
  # within a tolerance, not to the bit, so the compiled script need not give
  # the interpreter's bits.
  set(_qm_jit_gencode)
  foreach(_arch IN LISTS CMAKE_CUDA_ARCHITECTURES)
    string(REGEX REPLACE "-.*$" "" _arch "${_arch}")
    list(APPEND _qm_jit_gencode -gencode arch=compute_${_arch},code=lto_${_arch})
  endforeach()
  string(TOUPPER "${CMAKE_BUILD_TYPE}" _qm_bt)
  separate_arguments(_qm_jit_flags UNIX_COMMAND "${CMAKE_CUDA_FLAGS} ${CMAKE_CUDA_FLAGS_${_qm_bt}}")
  set(_qm_jit_ccbin)
  if(CMAKE_CUDA_HOST_COMPILER)
    set(_qm_jit_ccbin -ccbin ${CMAKE_CUDA_HOST_COMPILER})
  endif()
  # One fatbin per kernel (WP 27, lots L2-L4): 0 prices, 1 tangent, 2 adjoint.
  # A script links against the one it asks for, so its cubin holds no other.
  # nvcc writes something of its working directory in the fatbin, whose bytes
  # are the disk cache's key: run from the sources, not from the wheel's build
  # directory, which has a new name at each image build and made every cached
  # kernel stale at each deployment (#1039).
  set(_qm_jit_embeds)
  foreach(_kernel 0 1 2)
    set(_qm_jit_fatbin ${CMAKE_CURRENT_BINARY_DIR}/qm_script_jit_kernel_${_kernel}.fatbin)
    set(_qm_jit_embed ${CMAKE_CURRENT_BINARY_DIR}/qm_script_jit_kernel_${_kernel}_fatbin.cpp)
    add_custom_command(
      OUTPUT ${_qm_jit_fatbin}
      COMMAND ${CMAKE_CUDA_COMPILER} ${_qm_jit_ccbin} ${_qm_jit_flags} -std=c++20 --expt-relaxed-constexpr --fmad=true
              ${_qm_jit_gencode} -rdc=true -fatbin -DQM_JIT_KERNEL=${_kernel}
              -I${PROJECT_SOURCE_DIR}/include
              -MD -MF ${_qm_jit_fatbin}.d
              -o ${_qm_jit_fatbin} ${PROJECT_SOURCE_DIR}/src/gpu/script_jit_kernel.cu
      DEPENDS ${PROJECT_SOURCE_DIR}/src/gpu/script_jit_kernel.cu
      DEPFILE ${_qm_jit_fatbin}.d
      WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
      COMMENT "LTO-IR of the compiled-script kernel ${_kernel}"
      VERBATIM)
    add_custom_command(
      OUTPUT ${_qm_jit_embed}
      COMMAND ${CMAKE_COMMAND} -DINPUT=${_qm_jit_fatbin} -DOUTPUT=${_qm_jit_embed}
              -DSYMBOL=qm_script_jit_fatbin_${_kernel} -P ${PROJECT_SOURCE_DIR}/cmake/embed_binary.cmake
      DEPENDS ${_qm_jit_fatbin} ${PROJECT_SOURCE_DIR}/cmake/embed_binary.cmake
      VERBATIM)
    list(APPEND _qm_jit_embeds ${_qm_jit_embed})
  endforeach()
  target_sources(quantModeling PRIVATE src/gpu/script_jit.cpp ${_qm_jit_embeds})
  # Static: the wheel carries the compiler, the image needs no CUDA library
  # beyond the driver (whose functions script_jit.cpp takes from cudart).
  target_link_libraries(quantModeling PRIVATE CUDA::nvrtc_static CUDA::nvJitLink_static)
else()
  target_sources(quantModeling PRIVATE src/gpu/cpu_only.cpp)
endif()

target_include_directories(quantModeling
    PUBLIC
        ${PROJECT_SOURCE_DIR}/include
)

find_package(Eigen3 CONFIG REQUIRED)
target_link_libraries(quantModeling PUBLIC Eigen3::Eigen)

find_package(Threads REQUIRED)
target_link_libraries(quantModeling PUBLIC Threads::Threads)

target_compile_options(quantModeling PRIVATE
  $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang>:-Wall -Wextra -Wpedantic -Wconversion -Wshadow>
)

if(QM_NATIVE_ARCH)
  # -ffp-contract=off (#741): the host's FMA would let the compiler fuse
  # a * b + c wherever it sees one, and differently in each inlining
  # context, so the IR, whose operations round one by one, would stop
  # giving the bytecode's and the hand-written paths' bits (11 ScriptIr*
  # tests failed: mc::last_step_black's d1 = log(F/K)/sd + 0.5 sd, the
  # local-vol grid's Hermite weights, the model steps). Without contraction
  # every operation rounds as on the baseline ISA, so this build computes
  # the production's numbers (blueprint/wp/26-performance.md, section #741).
  target_compile_options(quantModeling PUBLIC
    $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang>:-march=native -ffp-contract=off>
  )
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
  # The baseline ISA, said rather than left to the compiler's default: some
  # distributions' GCC now targets x86-64-v3 (Ubuntu 26.04's amd64v3 variant,
  # which GitHub's ubuntu-latest runners install), where FMA contraction
  # moves the last bits of every path. The wheel, the production image and
  # the CI stay on the same ISA (measured and decided,
  # blueprint/wp/26-performance.md §14).
  target_compile_options(quantModeling PUBLIC
    $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang>:-march=x86-64>
  )
endif()

# ---- CLI ----
if(QM_BUILD_CLI)
  add_executable(quantModeling_cli main.cpp)
  target_link_libraries(quantModeling_cli PRIVATE quantModeling)
  target_compile_options(quantModeling_cli PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic -Wconversion -Wshadow>
  )

  # Lot X8 of blueprint/wp/23-xva.md: the cost of the CVA's sensitivities by
  # adjoint differentiation, against one valuation.
  add_executable(qm_xva_aad_bench benchmarks/xva_aad_cost.cpp)
  target_link_libraries(qm_xva_aad_bench PRIVATE quantModeling)
  # Item B6 of blueprint/wp/23-xva.md §20 (#154): the capital of a CVA and its
  # hedges, and the leverage ratio.
  add_executable(qm_xva_capital_figures benchmarks/xva_capital_figures.cpp)
  target_link_libraries(qm_xva_capital_figures PRIVATE quantModeling)
  # Item G9 of blueprint/wp/23-xva.md §20 (#154): the flows of the margin
  # period by a loop over the period against prefix sums.
  add_executable(qm_mpor_flows_bench benchmarks/mpor_flows.cpp)
  target_link_libraries(qm_mpor_flows_bench PRIVATE quantModeling)
  # Items A1, A2 and A8 of blueprint/wp/23-xva.md §20 (#154): the Bermudan
  # swaption's regression in the exposure engine against its lattice.
  add_executable(qm_bermudan_regression_bench benchmarks/bermudan_regression.cpp)
  target_link_libraries(qm_bermudan_regression_bench PRIVATE quantModeling)
  target_include_directories(qm_bermudan_regression_bench PRIVATE ${PROJECT_SOURCE_DIR}/tests)
  # WP 39 §8: one Bermudan under Hull-White and under Cheyette with a smile,
  # both fitted to the same Europeans.
  add_executable(qm_bermudan_two_models benchmarks/bermudan_two_models.cpp)
  target_link_libraries(qm_bermudan_two_models PRIVATE quantModeling)
  # Issue #154 C2: the CVA under a hazard that follows the level of rates.
  add_executable(qm_wrong_way_rates_study benchmarks/wrong_way_rates_study.cpp)
  target_link_libraries(qm_wrong_way_rates_study PRIVATE quantModeling)
  # SIMM per path of a Bermudan, to zero and to market rates (#154 S1, S2).
  add_executable(qm_bermudan_simm_bench benchmarks/bermudan_simm.cpp)
  target_link_libraries(qm_bermudan_simm_bench PRIVATE quantModeling)
  # X8-A1 of blueprint/wp/23-xva.md §20 (#154): the sensitivities of options
  # valued by regression against exposures that owe nothing to one.
  add_executable(qm_xva_regression_risks_bench benchmarks/xva_regression_risks.cpp)
  target_link_libraries(qm_xva_regression_risks_bench PRIVATE quantModeling)
  target_include_directories(qm_xva_regression_risks_bench PRIVATE ${PROJECT_SOURCE_DIR}/tests)
  # The smile between the options on a share (#173, blueprint/wp/23-xva.md):
  # one volatility, each option at its own, and the map of the smile.
  add_executable(qm_xva_smile_options benchmarks/xva_smile_options.cpp)
  target_link_libraries(qm_xva_smile_options PRIVATE quantModeling)
  # Issue #947: the bias a regression puts in the CVA of a script on rates.
  add_executable(qm_script_regression_bias benchmarks/script_regression_bias.cpp)
  target_link_libraries(qm_script_regression_bias PRIVATE quantModeling)
  target_include_directories(qm_script_regression_bias PRIVATE ${PROJECT_SOURCE_DIR}/tests)
  # Issue #311: the bias / noise trade-off of the Heston variance-parameter
  # risks by central differences with common random numbers, below Feller.
  add_executable(qm_heston_crn_bumps benchmarks/heston_crn_bumps.cpp)
  target_link_libraries(qm_heston_crn_bumps PRIVATE quantModeling)
  # Issue #317: Heston's discretisation bias, Euler against QE, against COS.
  add_executable(qm_heston_qe_bias benchmarks/heston_qe_bias.cpp)
  target_link_libraries(qm_heston_qe_bias PRIVATE quantModeling)
  # Issue #664: Grzelak-Oosterlee's H1-HW and H2-HW against the Monte-Carlo
  # Heston-Hull-White, and what each costs a calibration.
  add_executable(qm_heston_hull_white_h2 benchmarks/heston_hull_white_h2.cpp)
  target_link_libraries(qm_heston_hull_white_h2 PRIVATE quantModeling)
  # Issue #722: the Heston-Hull-White step's weak order by coupled levels,
  # Rao-Blackwellised given the variance's draws.
  add_executable(qm_heston_hull_white_order benchmarks/heston_hull_white_order.cpp)
  target_link_libraries(qm_heston_hull_white_order PRIVATE quantModeling)
  # Issue #749: its adjoint risks against bumps on the same draws, and their time.
  add_executable(qm_heston_hull_white_risks benchmarks/heston_hull_white_risks.cpp)
  target_link_libraries(qm_heston_hull_white_risks PRIVATE quantModeling)
  # Issue #494: the scripted Monte Carlo's RQMC standard error over many
  # seeds, against Lewis's exact Heston prices (benchmarks/rqmc_se_study.py).
  add_executable(qm_rqmc_se_study benchmarks/rqmc_se_study.cpp)
  target_link_libraries(qm_rqmc_se_study PRIVATE quantModeling)
  # Issue #432: the calibrated SLV's repricing of its own surface, split
  # into the Dupire grid's error (LV) and the leverage calibration's.
  add_executable(qm_slv_repricing benchmarks/slv_repricing.cpp)
  target_link_libraries(qm_slv_repricing PRIVATE quantModeling)
  # Issue #880: a frozen market with the local-vol grid the library makes now.
  add_executable(qm_slv_regrid benchmarks/slv_regrid.cpp)
  target_link_libraries(qm_slv_regrid PRIVATE quantModeling)
  # Issue #681: the PDE leverage read by the forward density, the backward
  # 2D PDE and the Monte Carlo, against Black-Scholes or local vol.
  add_executable(qm_slv_pde_vs_mc benchmarks/slv_pde_vs_mc.cpp)
  target_link_libraries(qm_slv_pde_vs_mc PRIVATE quantModeling)
  # Issue #432 lot 5: SLV calibrated to a Heston surface prices exotics as
  # Heston does (leverage 1 in theory).
  add_executable(qm_slv_heston_exotics benchmarks/slv_heston_exotics.cpp)
  target_link_libraries(qm_slv_heston_exotics PRIVATE quantModeling)
  # Issue #380 item 2: the knock-ins' European part in closed form against
  # the discretised model's Monte Carlo (BS, local vol, Heston, SLV).
  add_executable(qm_knock_in_european_part benchmarks/knock_in_european_part.cpp)
  target_link_libraries(qm_knock_in_european_part PRIVATE quantModeling)
  add_executable(qm_knock_in_equal_time benchmarks/knock_in_equal_time.cpp)
  target_link_libraries(qm_knock_in_equal_time PRIVATE quantModeling)
  # Issue #363: the multilevel corrections' variance decay, hard payoffs
  # against the conditional primitives (Giles & Szpruch 2012, §3.2-3.5).
  add_executable(qm_mlmc_conditional_bench benchmarks/mlmc_conditional.cpp)
  target_link_libraries(qm_mlmc_conditional_bench PRIVATE quantModeling)
  # Issue #374 lead 1: numerical smoothing (Bayer, Ben Hammouda & Tempone)
  # against the hard payoff and the conditioned knock-outs, a study (WP 26).
  add_executable(qm_numerical_smoothing_study benchmarks/numerical_smoothing_study.cpp)
  target_link_libraries(qm_numerical_smoothing_study PRIVATE quantModeling)
  # Issue #374, the other leads (blueprint/wp/41-beyond-multilevel.md), studies:
  # Richardson weights on the levels; nested multilevel for a CVA; FP32 paths
  # corrected in FP64; interpolants along an exposure profile; Markovian rough
  # Bergomi; a smoother SLV leverage. #950: the multilevel run's first level.
  foreach(study IN ITEMS ml2r_study nested_mlmc_cva fp32_levels_study chebyshev_exposure_study
                         markovian_rough_bergomi slv_leverage_smoothness multilevel_first_level)
    add_executable(qm_${study} benchmarks/${study}.cpp)
    target_link_libraries(qm_${study} PRIVATE quantModeling)
    target_compile_options(qm_${study} PRIVATE
      $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic -Wconversion -Wshadow>)
  endforeach()
  # Its vectorised loops hold selects that GCC only vectorises without traps.
  target_compile_options(qm_fp32_levels_study PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-fno-trapping-math>)
  # Issue #748: the library's numerically smoothed levels against the
  # conditioned writings on the same draws (variances, beta, cost).
  add_executable(qm_mlmc_numerical_smoothing_bench benchmarks/mlmc_numerical_smoothing.cpp)
  target_link_libraries(qm_mlmc_numerical_smoothing_bench PRIVATE quantModeling)
  # Issue #747: the analytic preintegration of digitals and daily knock-outs
  # against today's writings (bias, delta's variance, price, time a path).
  add_executable(qm_preintegration_bench benchmarks/preintegration.cpp)
  target_link_libraries(qm_preintegration_bench PRIVATE quantModeling)
  # The same under Bates, where jumps refuse the conditioned writings.
  add_executable(qm_preintegration_bates_bench benchmarks/preintegration_bates.cpp)
  target_link_libraries(qm_preintegration_bates_bench PRIVATE quantModeling)
  # Issue #747: the same preintegration under rough Bergomi, against the
  # smoothed thresholds at the site's widths.
  add_executable(qm_preintegration_rough_bench benchmarks/preintegration_rough.cpp)
  target_link_libraries(qm_preintegration_rough_bench PRIVATE quantModeling)
  # Issue #747: the library's autocalls against the page's greeks route.
  add_executable(qm_preintegration_autocalls_bench benchmarks/preintegration_autocalls.cpp)
  target_link_libraries(qm_preintegration_autocalls_bench PRIVATE quantModeling)
  # Issue #747, SLV: numerical smoothing along W_perp where the leverage reads
  # the spot, price, delta and gamma against the site's routes (a study).
  add_executable(qm_slv_numerical_smoothing benchmarks/slv_numerical_smoothing.cpp)
  target_link_libraries(qm_slv_numerical_smoothing PRIVATE quantModeling)
  # Issue #656: unbiased greeks of discontinuous payoffs by a boundary
  # correction (Lakshtanov 2026) against the smoothing widths, CPU.
  add_executable(qm_boundary_correction_bench benchmarks/boundary_correction.cpp)
  target_link_libraries(qm_boundary_correction_bench PRIVATE quantModeling)
  # Issue #892: what the smoothing widths cost the page's delta and gamma under
  # Heston and SLV on a frozen market, CPU.
  add_executable(qm_smoothing_width_sv_bench benchmarks/smoothing_width_sv.cpp)
  target_link_libraries(qm_smoothing_width_sv_bench PRIVATE quantModeling)
  # Issue #908: SLV's risks to the variance parameters, bumped by Euler and by
  # QE, against a finite-difference reference, CPU.
  add_executable(qm_slv_variance_risks_bench benchmarks/slv_variance_risks.cpp)
  target_link_libraries(qm_slv_variance_risks_bench PRIVATE quantModeling)
  # Issue #488: the LSM's dual bound and exercise-frequency extrapolation on
  # Longstaff-Schwartz's 20 puts, against the Bermudan and American oracles.
  add_executable(qm_lsm_dual_bench benchmarks/lsm_dual.cpp)
  target_link_libraries(qm_lsm_dual_bench PRIVATE quantModeling)
  target_include_directories(qm_lsm_dual_bench PRIVATE ${PROJECT_SOURCE_DIR}/tests)
  # Issue #692: the LSM pilot's time and heap allocations, compiled and on
  # the tree evaluator, and the library's early-exercise prices to the bit.
  add_executable(qm_lsm_pilot_bench benchmarks/lsm_pilot.cpp)
  target_link_libraries(qm_lsm_pilot_bench PRIVATE quantModeling)
  target_compile_definitions(qm_lsm_pilot_bench PRIVATE QM_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
  # Issue #691: the American put's rule under Heston with and without vol()
  # among its regressors, against the 2D PDE.
  add_executable(qm_lsm_vol_bench benchmarks/lsm_stochastic_vol.cpp)
  target_link_libraries(qm_lsm_vol_bench PRIVATE quantModeling)
  # Issue #686: a daily Bermudan's time error against the floor of steps
  # after each exercise date.
  add_executable(qm_pde_exercise_floor benchmarks/pde_exercise_floor.cpp)
  target_link_libraries(qm_pde_exercise_floor PRIVATE quantModeling)
  # WP 26 lot P0: hand-written reference paths, the ceiling of the script
  # engine's CPU rows in benchmarks/perf_matrix.py.
  add_executable(qm_reference_bench benchmarks/reference/reference_cpu.cpp)
  target_link_libraries(qm_reference_bench PRIVATE quantModeling)
  # Lots P1a / P1f: the script engine against the reference paths, one
  # CPU thread, same paths.
  # WP 27 lot L7: the CPU tape against the adjoint built from the IR.
  add_executable(qm_script_ir_adjoint_bench benchmarks/script_ir_adjoint_bench.cpp)
  target_link_libraries(qm_script_ir_adjoint_bench PRIVATE quantModeling)
  target_compile_definitions(qm_script_ir_adjoint_bench PRIVATE
    QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library")
  # Issue #615: the page's multi-asset default under 'auto' (local vol on
  # three Dupire surfaces, the CPU tape's adjoint), on the production's cores.
  add_executable(qm_multi_asset_lv_bench benchmarks/multi_asset_local_vol_bench.cpp)
  target_link_libraries(qm_multi_asset_lv_bench PRIVATE quantModeling)
  target_compile_definitions(qm_multi_asset_lv_bench PRIVATE
    QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library")
  add_executable(qm_script_cpu_bench benchmarks/script_cpu_bench.cpp)
  target_link_libraries(qm_script_cpu_bench PRIVATE quantModeling)
  target_include_directories(qm_script_cpu_bench PRIVATE ${PROJECT_SOURCE_DIR}/benchmarks)
  add_executable(qm_price_script examples/scripting/price_script.cpp)
  target_link_libraries(qm_price_script PRIVATE quantModeling)
  target_compile_options(qm_price_script PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic -Wconversion -Wshadow>
  )
endif()

# ---- Tests (GoogleTest) ----
if(QM_BUILD_TESTS)
  include(CTest)
  enable_testing()

  find_package(GTest CONFIG REQUIRED)
  find_package(yaml-cpp CONFIG REQUIRED)

  # Issue #505: the QE step's bias on Europeans and on realised variance, by
  # Monte Carlo and by a deterministic recursion (WP 34 § #505 batch 16;
  # here, beside the tests, for the template's dates).
  add_executable(qm_heston_qe_505_b16 benchmarks/heston_qe_505_b16.cpp)
  target_include_directories(qm_heston_qe_505_b16 PRIVATE tests/support)
  target_compile_definitions(qm_heston_qe_505_b16 PRIVATE
    QM_LIBRARY_CASES_DIR="${PROJECT_SOURCE_DIR}/tests/library_cases"
    QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library")
  target_link_libraries(qm_heston_qe_505_b16 PRIVATE quantModeling yaml-cpp::yaml-cpp)

  add_executable(quantModeling_tests
    tests/testAADNumber.cpp
    tests/testAADTape.cpp
    tests/testAADSimulation.cpp
    tests/testAADMulti.cpp
    tests/testAADExpression.cpp
    tests/testAADSecondOrder.cpp
    tests/testMultiAssetBSSimModel.cpp
    tests/testMultiAssetLocalVolSimModel.cpp
    tests/testMultiAssetLocalVolIr.cpp
    tests/testLocalVolStepAad.cpp
    tests/testLocalVolSimModel.cpp
    tests/testMlmc.cpp
    tests/testNumericalSmoothing.cpp
    tests/testLibrarySmoothingWidth.cpp
    tests/testPreintegration.cpp
    tests/testPreintegrationBates.cpp
    tests/testPreintegrationRoughBergomi.cpp
    tests/testPreintegrationAutocalls.cpp
    tests/testPreintegrationSlv.cpp
    tests/testPreintegrationSlvIr.cpp
    tests/testPreintegrationIr.cpp
    tests/testMertonJumpDiffusionSimModel.cpp
    tests/testKouJumpDiffusionSimModel.cpp
    tests/testBatesSimModel.cpp
    tests/testJumpCalibration.cpp
    tests/testScriptJumpModels.cpp
    tests/testMultiAssetBates.cpp
    tests/testSABRSimModel.cpp
    tests/testVasicekSimModel.cpp
    tests/testSLVSimModel.cpp
    tests/testSLVHestonExotics.cpp
    tests/testVarianceRisksCrn.cpp
    tests/testRoughBergomiSimModel.cpp
    tests/testRoughKernelFactors.cpp
    tests/testSchwartzSmithSimModel.cpp
    tests/testThreadPool.cpp
    tests/testCompileSlot.cpp
    tests/testThreadLocale.cpp
    tests/testRNGSkipTo.cpp
    tests/testParallelAAD.cpp
    tests/testScriptAnalysis.cpp
    tests/testScriptModels.cpp
    tests/testDate.cpp
    tests/testConventions.cpp
    tests/testCalendars.cpp
    tests/testSchedule.cpp
    tests/testTimeline.cpp
    tests/testSimModelClone.cpp
    tests/testBarrierMonitoring.cpp
    tests/testLastStep.cpp
    tests/testLastStepCheck.cpp
    tests/testAndreasenHuge.cpp
    tests/testESSVI.cpp
    tests/testESSVISuperbucket.cpp
    tests/testKnockOut.cpp
    tests/testScriptStop.cpp
    tests/testAnalyticControls.cpp
    tests/testScriptParser.cpp
    tests/testScriptEval.cpp
    tests/testScriptDomain.cpp
    tests/testScriptFuzzy.cpp
    tests/testScriptParity.cpp
    tests/testScriptForward.cpp
    tests/testScriptVol.cpp
    tests/testScriptSeasoned.cpp
    tests/testSimulationEngine.cpp
    tests/testBSAna.cpp
    tests/testZeroVolLimits.cpp
    tests/testBarrierSmallVol.cpp
    tests/testLiteratureCorpus.cpp
    tests/testModelFreeIdentities.cpp
    tests/testAmericanOracle.cpp
    tests/testLsmDual.cpp
    tests/testAmericanAlo.cpp
    tests/testBarrierLookbackLiterature.cpp
    tests/testAsianLiterature.cpp
    tests/testHestonLiterature.cpp
    tests/testJumpLiterature.cpp
    tests/testLocalVolLiterature.cpp
    tests/testSABRLiterature.cpp
    tests/testForwardOptionSABR.cpp
    tests/testMultiAssetLiterature.cpp
    tests/testMinMaxLowVol.cpp
    tests/testVolDerivativesLiterature.cpp
    tests/testSeasonedVarianceSwap.cpp
    tests/testRatesLiterature.cpp
    tests/testSpecialFunctions.cpp
    tests/testFxCommodityLiterature.cpp
    tests/testFxConventions.cpp
    tests/testSchwartzSmith.cpp
    tests/testCreditLiterature.cpp
    tests/testXvaLiterature.cpp
    tests/testQuanto.cpp
    tests/testBSMC.cpp
    tests/testAsianOption.cpp
    tests/testVanillaVR.cpp
    tests/testSmoothing.cpp
    tests/testLookback.cpp
    tests/testBasket.cpp
    tests/testFuture.cpp
    tests/testBonds.cpp
    tests/testDigital.cpp
    tests/testBarrier.cpp
    tests/testBinomial.cpp
    tests/testTreeGreeks.cpp
    tests/testTrinomial.cpp
    tests/testPDE.cpp
    tests/testPDEAdjoint.cpp
    tests/testPDEAdjoint2D.cpp
    tests/testPDEBarrier.cpp
    tests/testPDECashDividend.cpp
    tests/testBookValuation.cpp
    tests/testPnlExplain.cpp
    tests/testAutocallNote.cpp
    tests/testSmileNodes.cpp
    tests/testLocalVolDelta.cpp
    tests/testPDEForward.cpp
    tests/testPDEHeston.cpp
    tests/testSLVPDE.cpp
    tests/testSLVStepLeverage.cpp
    tests/testDiscountCurve.cpp
    tests/testForwardCurve.cpp
    tests/testForwardCurveModels.cpp
    tests/testCurveClosedForms.cpp
    tests/testCurveBootstrap.cpp
    tests/testCredit.cpp
    tests/testMertonStructural.cpp
    tests/testBlackCoxStructural.cpp
    tests/testExposureMetrics.cpp
    tests/testXvaIntegrals.cpp
    tests/testExposureDates.cpp
    tests/testExposureEngine.cpp
    tests/testCrossCurrencyBasisSwap.cpp
    tests/testCrossCurrencyExposure.cpp
    tests/testCrossCurrencyXvaRisks.cpp
    tests/testMultiAssetExposure.cpp
    tests/testSmileOptions.cpp
    tests/testSpotVolatilityTermStructure.cpp
    tests/testCurrencyAndShares.cpp
    tests/testEarlyExerciseExposure.cpp    tests/testSpotScriptExposure.cpp    tests/testJumpAtDefault.cpp    tests/testWrongWayEverywhere.cpp    tests/testFunding.cpp    tests/testCollateralChoice.cpp    tests/testExposureRegression.cpp    tests/testBermudanNodes.cpp    tests/testRegressionCertificate.cpp
    tests/testPilotTargets.cpp
    tests/testMlp.cpp
    tests/testExposureScript.cpp
    tests/testCollateral.cpp
    tests/testInitialMargin.cpp
    tests/testCapitalProjection.cpp
    tests/testCvaHedges.cpp
    tests/testLeverageProjection.cpp
    tests/testCapitalFutureDelta.cpp
    tests/testInternalModelCapital.cpp
    tests/testCapitalUnderlyingPaths.cpp
    tests/testCapitalReduction.cpp
    tests/testWrongWayRisk.cpp
    tests/testWrongWayRates.cpp
    tests/testSimm.cpp
    tests/testSimmPaths.cpp
    tests/testSimmBermudan.cpp
    tests/testSimmScript.cpp
    tests/testSimmPortfolio.cpp
    tests/testExposureProgram.cpp
    tests/testRegressionXvaRisks.cpp
    tests/testXvaRisks.cpp
    tests/testXvaRisksMarginCapital.cpp
    tests/testXvaMarketRisks.cpp
    tests/testSaCvaFxEquity.cpp
    tests/testXvaReport.cpp
    tests/testHistoricalMeasure.cpp
    tests/testHistoricalCurrencies.cpp
    tests/testFrtbSbm.cpp
    tests/testFrtbDefaultRisk.cpp
    tests/testFrtbLookThrough.cpp
    tests/testFrtbSecuritisation.cpp
    tests/testTradeRisks.cpp
    tests/testSaCcr.cpp
    tests/testRegulatoryCapital.cpp
    tests/testRates.cpp
    tests/testLsm.cpp
    tests/testBlockedRegression.cpp
    tests/testHybrid.cpp
    tests/testCheyette.cpp
    tests/testCheyetteSv.cpp
    tests/testHestonHullWhite.cpp
    tests/testHestonHullWhiteH1.cpp
    tests/testHestonHullWhiteExact.cpp
    tests/testHestonHullWhiteAad.cpp
    tests/testHestonHullWhiteIr.cpp
    tests/testHestonHullWhiteRefusal.cpp
    tests/testHybridCurveAdjoints.cpp
    tests/testHybridCarryCurve.cpp
    tests/testCurveAwareBSSimModel.cpp
    tests/testRawVolSurface.cpp
    tests/testSVI.cpp
    tests/testSVICalibration.cpp
    tests/testSVISurface.cpp
    tests/testDupireFromSVI.cpp
    tests/testVolSurfacePipeline.cpp
    tests/testSABR.cpp
    tests/testSABRPDE.cpp
    tests/testSABRCalibration.cpp
    tests/testHestonCalibration.cpp
    tests/testSuperbucket.cpp
    tests/testModelRecommendation.cpp
    tests/testHeston.cpp
    tests/testHestonCOS.cpp
    tests/testHestonQE.cpp
    tests/testHestonQEStep.cpp
    tests/testRoughBergomi.cpp
    tests/testRoughBergomiHybrid.cpp
    tests/testRoughBergomiCalibration.cpp
    tests/testPathSimulation.cpp
    tests/testPathDistribution.cpp
    tests/testLocalVol.cpp
    tests/testGridSearch.cpp
    tests/testUtils.cpp
    tests/testRegistry.cpp
    tests/testAmericanLsm.cpp
    tests/testModels.cpp
    tests/testShortRateModels.cpp
    tests/testStructuredProducts.cpp
    tests/testNewProducts.cpp
    tests/testInverseNormal.cpp
    tests/testSobol.cpp
    tests/testCalibrationStop.cpp
    tests/testLevenbergMarquardt.cpp
    tests/testPhilox.cpp
    tests/testLogicalBlocks.cpp
    tests/testScriptBytecode.cpp
    tests/testScriptCudaCodegen.cpp
    tests/testScriptIr.cpp
    tests/testScriptIrPath.cpp
    tests/testScriptIrExercise.cpp
    tests/testScriptIrAd.cpp
    tests/testScriptIrRoughBergomi.cpp
    tests/testScriptIrLastStep.cpp
    tests/testScriptIrVibrato.cpp
    tests/testScriptBatch.cpp
    tests/testSamplerDefault.cpp
    tests/testDual.cpp
    tests/testClosedFormGreeks.cpp
    tests/testMultiControl.cpp
    tests/testVarianceReduction.cpp
    tests/testSobolAndImportance.cpp
    tests/testSobolOwen.cpp
    tests/testBrownianPca.cpp
    tests/testSimulationThreads.cpp
  )

  target_link_libraries(quantModeling_tests
    PRIVATE
      quantModeling
      GTest::gtest_main
      yaml-cpp::yaml-cpp
  )

  # The script library (blueprint WP 19 lot G2 prices every product of it).
  target_compile_definitions(quantModeling_tests PRIVATE
    QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library"
    QM_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/tests/data"
    # SPY's frozen market (benchmarks/slv_freeze_market.py).
    QM_SLV_MARKET="${PROJECT_SOURCE_DIR}/benchmarks/data/slv_spy_2026-12-04.txt"
    # The literature reference corpus (blueprint WP 34).
    QM_LITERATURE_DIR="${PROJECT_SOURCE_DIR}/tests/literature"
    # The library's templates rendered on the tests' term sheets (WP 36 lot 6).
    QM_LIBRARY_CASES_DIR="${PROJECT_SOURCE_DIR}/tests/library_cases"
  )

  target_compile_options(quantModeling_tests PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic -Wconversion -Wshadow>
  )

  include(GoogleTest)
  # Suites named *Long keep a slow test's full resolution where the CI runs a
  # faster, coarser twin (#733): labelled `long`, left out of the CI (ctest
  # -LE long) and of test_affected.py's level 1, run by its --pr level.
  gtest_discover_tests(quantModeling_tests TEST_FILTER "-*Long.*")
  gtest_discover_tests(quantModeling_tests TEST_FILTER "*Long.*" PROPERTIES LABELS long)

  # GPU tests: only with the CUDA backend, labelled so that they can be run
  # (or skipped) as a group -- `ctest -L gpu`. The GitHub CI has no GPU and
  # never builds them.
  if(QM_ENABLE_CUDA)
    add_executable(quantModeling_gpu_tests
      tests/gpu/testGpuVanilla.cpp
      tests/gpu/testGpuPaths.cpp
      tests/gpu/testGpuScripts.cpp
      tests/gpu/testGpuForward.cpp
      tests/gpu/testGpuVol.cpp
      tests/gpu/testGpuHestonHullWhite.cpp
      tests/gpu/testGpuForwardCurve.cpp
      tests/gpu/testGpuScriptJit.cpp
      tests/gpu/testGpuParallelUnits.cpp
      tests/gpu/testGpuRisks.cpp
      tests/gpu/testGpuPreintegration.cpp
      tests/gpu/testGpuMultiAssetLocalVol.cpp
      tests/gpu/testGpuRoughBergomi.cpp
      tests/gpu/testGpuSobolIs.cpp
      tests/gpu/testGpuTwoCards.cpp
      tests/gpu/testGpuMlqmc.cpp
      tests/gpu/testGpuExposure.cpp
      tests/gpu/testGpuSlvCalibration.cpp
      tests/gpu/testGpuPdeAdi.cpp
      tests/gpu/testGpuOutOfMemory.cpp
      tests/gpu/testGpuSabr.cpp
      tests/gpu/testGpuVarianceRisksCrn.cpp
    )
    target_link_libraries(quantModeling_gpu_tests PRIVATE quantModeling GTest::gtest_main)
    target_compile_definitions(quantModeling_gpu_tests PRIVATE
      QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library"
      QM_SLV_MARKET="${PROJECT_SOURCE_DIR}/benchmarks/data/slv_spy_2026-12-04.txt"
    )
    target_compile_options(quantModeling_gpu_tests PRIVATE
      $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic -Wconversion -Wshadow>
    )
    gtest_discover_tests(quantModeling_gpu_tests PROPERTIES LABELS gpu)
    # The development kernel cache's clean-up, run by scripts/test_affected.py
    # before the GPU suite (issue #620).
    add_executable(qm_kernel_cache tools/qm_kernel_cache.cpp)
    target_link_libraries(qm_kernel_cache PRIVATE quantModeling)
  endif()
endif()

# ---- Benchmarks (google-benchmark) ----
if(QM_BUILD_BENCHMARKS)
  find_package(benchmark CONFIG REQUIRED)

  add_executable(quantModeling_bench
    benchmarks/bench_vanilla_mc.cpp
    benchmarks/bench_aad_basket.cpp
  )
  target_link_libraries(quantModeling_bench
    PRIVATE
      quantModeling
      benchmark::benchmark_main
  )
  target_compile_options(quantModeling_bench PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra>
  )
endif()

# ---- GPU benchmark (blueprint/wp/19-gpu.md §9) ----
# Not google-benchmark: the metric is the wall time to reach a target standard
# error, not paths per second. A command-line tool like the CLI: the wheel
# build has neither.
if(QM_ENABLE_CUDA AND QM_BUILD_CLI)
  # WP 33 lot G: a strip of strikes by the 2D ADI PDE, CPU against GPU.
  add_executable(qm_gpu_pde_adi_bench benchmarks/gpu_pde_adi.cpp)
  target_link_libraries(qm_gpu_pde_adi_bench PRIVATE quantModeling)
  # Issue #751: Heston-Hull-White, CPU against GPU.
  add_executable(qm_heston_hull_white_gpu_bench benchmarks/heston_hull_white_gpu.cpp)
  target_link_libraries(qm_heston_hull_white_gpu_bench PRIVATE quantModeling)
  # Issue #600: the /simulation page's SABR distribution, CPU against GPU.
  add_executable(qm_sabr_distribution_bench benchmarks/sabr_distribution.cpp)
  target_link_libraries(qm_sabr_distribution_bench PRIVATE quantModeling)
  target_compile_definitions(qm_sabr_distribution_bench PRIVATE QM_BENCH_SABR_DEVICE)
  # Issue #632: Antonov-Spector 2012's Monte Carlo tables against ours on the
  # GPU (1e7 paths a table) and the 2D PDE.
  add_executable(qm_sabr_antonov_spector_mc_bench benchmarks/sabr_antonov_spector_mc.cpp)
  target_link_libraries(qm_sabr_antonov_spector_mc_bench PRIVATE quantModeling)
  target_include_directories(qm_sabr_antonov_spector_mc_bench PRIVATE ${PROJECT_SOURCE_DIR}/tests)
  add_executable(qm_gpu_bench benchmarks/gpu_time_to_error.cpp)
  target_link_libraries(qm_gpu_bench PRIVATE quantModeling)
  # Lot X7 of blueprint/wp/23-xva.md: the exposure of a netting set, time for
  # a given error of its CVA.
  add_executable(qm_gpu_exposure_bench benchmarks/gpu_exposure.cpp)
  target_link_libraries(qm_gpu_exposure_bench PRIVATE quantModeling)
  # Lot G3: the generic variance reduction, measured over independent seeds.
  add_executable(qm_gpu_vr_bench benchmarks/gpu_variance_reduction.cpp)
  target_link_libraries(qm_gpu_vr_bench PRIVATE quantModeling)
  target_compile_definitions(qm_gpu_vr_bench PRIVATE
    QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library")
  # Lot G3: model risks, GPU (duals, per-path adjoint) against the CPU tape.
  # WP 26 §26.2: the GPU's multilevel corrections of step quantities, the
  # coarse path conditioned on the fine one and not, on fixed levels.
  add_executable(qm_gpu_mlqmc_conditional_bench benchmarks/gpu_mlqmc_conditional.cpp)
  target_link_libraries(qm_gpu_mlqmc_conditional_bench PRIVATE quantModeling)
  # Issue #949: rough Bergomi by its exponential factors, CPU and card.
  add_executable(qm_gpu_rough_script_bench benchmarks/gpu_rough_script.cpp)
  target_link_libraries(qm_gpu_rough_script_bench PRIVATE quantModeling)
  add_executable(qm_gpu_risk_bench benchmarks/gpu_risks.cpp)
  target_link_libraries(qm_gpu_risk_bench PRIVATE quantModeling)
  target_compile_definitions(qm_gpu_risk_bench PRIVATE
    QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library")
  # Lot G4: the table of blueprint §9 -- 1 and n CPU threads, 1 and 2 V100.
  add_executable(qm_gpu_table_bench benchmarks/gpu_table.cpp)
  target_link_libraries(qm_gpu_table_bench PRIVATE quantModeling)
  target_compile_definitions(qm_gpu_table_bench PRIVATE
    QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library")
  # Owen scrambling vs the digital shift on every library script.
  # WP 26 lot P0: the same reference paths on one GPU.
  add_executable(qm_gpu_reference_bench benchmarks/reference/reference_gpu.cu)
  target_link_libraries(qm_gpu_reference_bench PRIVATE quantModeling)
  # Numerical smoothing as a multilevel level's estimator on the card, against
  # the conditioned writing (issue #748): a prototype, not adopted.
  add_executable(qm_gpu_numerical_smoothing_bench benchmarks/gpu_numerical_smoothing.cu)
  target_link_libraries(qm_gpu_numerical_smoothing_bench PRIVATE quantModeling)
  # Without the first flag its kernels compile and return nothing but zeros.
  target_compile_options(qm_gpu_numerical_smoothing_bench PRIVATE
    $<$<COMPILE_LANGUAGE:CUDA>:--expt-relaxed-constexpr -Xcudafe=--diag_suppress=611>)
  # Lot P1b of blueprint/wp/26-performance.md: compiled scripts against the
  # interpreter, on the reference products.
  add_executable(qm_script_jit_bench benchmarks/script_jit_bench.cpp)
  target_link_libraries(qm_script_jit_bench PRIVATE quantModeling)
  add_executable(qm_gpu_owen_bench benchmarks/sobol_owen.cpp)
  target_link_libraries(qm_gpu_owen_bench PRIVATE quantModeling)
  target_compile_definitions(qm_gpu_owen_bench PRIVATE
    QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library")
  add_executable(qm_gpu_fuzzy_eps_bench benchmarks/fuzzy_eps.cpp)
  target_link_libraries(qm_gpu_fuzzy_eps_bench PRIVATE quantModeling)
  target_compile_definitions(qm_gpu_fuzzy_eps_bench PRIVATE
    QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library")
  add_executable(qm_gpu_paths_bench benchmarks/sobol_paths.cpp)
  target_link_libraries(qm_gpu_paths_bench PRIVATE quantModeling)
  target_compile_definitions(qm_gpu_paths_bench PRIVATE
    QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library")
  add_executable(qm_gpu_discontinuous_bench benchmarks/sobol_discontinuous.cpp)
  target_link_libraries(qm_gpu_discontinuous_bench PRIVATE quantModeling)
  target_compile_definitions(qm_gpu_discontinuous_bench PRIVATE
    QM_PRODUCT_LIBRARY_DIR="${PROJECT_SOURCE_DIR}/api/app/product_library")
  # Our Sobol and Philox against cuRAND's (.claude/skills/hpc-finance/libraries.md).
  add_executable(qm_gpu_rng_bench benchmarks/gpu_rng_vs_curand.cu)
  target_link_libraries(qm_gpu_rng_bench PRIVATE quantModeling CUDA::curand)
endif()

# ---- Python binding (pybind11) ----
if(QM_BUILD_PYTHON)
  # Build stamp read by quantmodeling.build_sha() (blueprint WP 18a §5.1): an
  # audit event records exactly which native build produced a valuation, which
  # is what lot 18e's replay endpoint compares against.
  #
  # It is a digest of the native sources' CONTENT (include/, src/, the CMake
  # files), not the git commit: the Docker build context has no .git (so a
  # commit SHA came out "unknown" in production), and a commit SHA would have
  # to enter the C++ build stage, rebuilding the library on every deploy even
  # when only the front changed. The same sources give the same stamp, a dirty
  # tree a different one. Computed at configure time: an incremental local
  # build refreshes it on the next reconfigure.
  file(GLOB_RECURSE _qm_stamp_files CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cu
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cuh
    ${CMAKE_CURRENT_SOURCE_DIR}/bindings/*.txt
  )
  list(APPEND _qm_stamp_files ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt)
  list(SORT _qm_stamp_files)
  set(_qm_stamp_manifest "")
  foreach(_qm_file IN LISTS _qm_stamp_files)
    file(SHA256 ${_qm_file} _qm_file_hash)
    file(RELATIVE_PATH _qm_rel ${CMAKE_CURRENT_SOURCE_DIR} ${_qm_file})
    string(APPEND _qm_stamp_manifest "${_qm_rel} ${_qm_file_hash}\n")
  endforeach()
  string(SHA256 QM_BUILD_SHA "${_qm_stamp_manifest}")
  string(SUBSTRING ${QM_BUILD_SHA} 0 12 QM_BUILD_SHA)
  message(STATUS "quantmodeling build stamp: ${QM_BUILD_SHA}")

  add_subdirectory(bindings/python)
endif()

# ---- Warnings as errors (#541) ----
# On every C++ target of the project that carries the warning flags above.
if(QM_WARNINGS_AS_ERRORS)
  foreach(qm_target quantModeling quantModeling_cli qm_price_script quantModeling_tests quantModeling_gpu_tests)
    if(TARGET ${qm_target})
      target_compile_options(${qm_target} PRIVATE $<$<COMPILE_LANG_AND_ID:CXX,GNU,Clang>:-Werror>)
    endif()
  endforeach()
endif()
