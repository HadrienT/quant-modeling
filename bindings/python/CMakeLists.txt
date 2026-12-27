cmake_minimum_required(VERSION 3.20)

# Use CMake's modern FindPython instead of the removed FindPythonInterp /
# FindPythonLibs (CMP0148). The old path guesses /usr/include/python3.X, which
# is wrong for a uv-managed, pyenv or otherwise non-system interpreter — the
# case that fails with "pybind11::module includes non-existent path". FindPython
# locates headers and libs from the active interpreter instead.
set(PYBIND11_FINDPYTHON ON)

# The interpreter the module is built for (#713). vcpkg's pybind11 port
# depends on its own python3 port, whose vcpkg-cmake-wrapper.cmake hijacks
# find_package(Python): it forces vcpkg's headers and library (3.12) and, with
# no interpreter hint, vcpkg's interpreter. A plain
# `cmake --preset default -DQM_BUILD_PYTHON=ON` then built a module for
# vcpkg's 3.12 that the repository's venv cannot import, and with
# -DPython_EXECUTABLE=<venv python> it failed with "Could NOT find Python
# (missing: Development.Module)" (3.13 interpreter, 3.12 headers). Find the
# active interpreter's own development module first, past the wrapper
# (_find_package is CMake's builtin that the vcpkg toolchain overrides);
# pybind11 then reuses it (it searches only when Python_FOUND is unset).
# scikit-build-core (pyproject.toml: scripts/build_wheel.sh,
# scripts/dev_install.sh) passes its interpreter's artifacts itself: that path
# is left as it was.
if(NOT SKBUILD)
  if(COMMAND _find_package)
    set(_qm_find_python _find_package)
  else()
    set(_qm_find_python find_package)
  endif()
  # pyproject.toml's requires-python; a venv's interpreter before the system's
  # (FindPython's Python_FIND_VIRTUALENV default), -DPython_EXECUTABLE=...
  # chooses another one.
  cmake_language(CALL ${_qm_find_python} Python 3.10
    COMPONENTS Interpreter Development.Module)
  if(NOT Python_FOUND)
    message(FATAL_ERROR
      "QM_BUILD_PYTHON=ON: no Python >= 3.10 with its development headers "
      "(Python.h) was found for the interpreter "
      "'${Python_EXECUTABLE}'. Install them (Debian: python3-dev), choose "
      "another interpreter with -DPython_EXECUTABLE=/path/to/python, or build "
      "the module the supported way: scripts/dev_install.sh (editable install "
      "into .venv) or scripts/build_wheel.sh (wheel in dist/).")
  endif()
  message(STATUS "quantmodeling Python module for ${Python_EXECUTABLE} "
                 "(${Python_VERSION})")
endif()

# pybind11 via vcpkg (CONFIG)
find_package(pybind11 CONFIG REQUIRED)

# Module Python (generates .so / .pyd importable)
# One translation unit per domain (common.hpp): a header change recompiles only
# the bindings that use it, and the units compile in parallel.
pybind11_add_module(quantmodeling
  module.cpp
  bind_core.cpp
  bind_pricing.cpp
  bind_rates.cpp
  bind_market.cpp
  bind_simm.cpp
  bind_xva.cpp
  bind_frtb.cpp
  bind_trade_risks.cpp
  bind_scripting.cpp
  bind_book.cpp
)

target_include_directories(quantmodeling PRIVATE
  ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(quantmodeling PRIVATE quantModeling)

target_compile_definitions(quantmodeling PRIVATE QM_BUILD_SHA="${QM_BUILD_SHA}")

# Optional
target_compile_features(quantmodeling PRIVATE cxx_std_20)

install(TARGETS quantmodeling
  LIBRARY DESTINATION .
  RUNTIME DESTINATION .
  ARCHIVE DESTINATION .
)
