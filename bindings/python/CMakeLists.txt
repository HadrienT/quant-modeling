cmake_minimum_required(VERSION 3.20)

# Use CMake's modern FindPython instead of the removed FindPythonInterp /
# FindPythonLibs (CMP0148). The old path guesses /usr/include/python3.X, which
# is wrong for a uv-managed, pyenv or otherwise non-system interpreter — the
# case that fails with "pybind11::module includes non-existent path". FindPython
# locates headers and libs from the active interpreter instead.
set(PYBIND11_FINDPYTHON ON)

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
  bind_xva.cpp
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
