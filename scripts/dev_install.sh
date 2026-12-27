#!/usr/bin/env bash
#
# Editable, incrementally-rebuilding install of the `quantmodeling` extension.
#
# Runs once to set things up. Afterwards `import quantmodeling` recompiles only
# the C++ translation units that changed (scikit-build-core's editable.rebuild),
# reusing the persistent CMake build directory build/pypkg. No wheel packaging,
# no --force-reinstall round-trip.
#
#   - Fast inner loop for API / notebook work: edit a .cpp, restart the process,
#     next import rebuilds that file only (~1-3 s).
#   - Those rebuilds run at nice -n 15 with at most 24 compilations and one
#     link (ninja job pools, pyproject.toml's editable override, #680).
#     SKBUILD_EDITABLE_SKIP=<repo>/build/pypkg imports without rebuilding.
#   - Use scripts/build_wheel.sh instead to produce a distributable wheel in
#     dist/ (isolated build, for releases).
#
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

# Reuse an already-active virtualenv; otherwise fall back to .venv.
if [[ -z "${VIRTUAL_ENV:-}" ]]; then
  if [[ ! -d .venv ]]; then
    python3 -m venv .venv 2>/dev/null || uv venv .venv
  fi
  # shellcheck disable=SC1091
  source .venv/bin/activate
fi

# Package installer: uv (fast, and what typically creates .venv here) if present,
# otherwise pip. A uv-created venv has no pip, so uv must win when available.
if command -v uv >/dev/null 2>&1; then
  PIP=(uv pip)
elif python -m pip --version >/dev/null 2>&1; then
  PIP=(python -m pip)
  python -m pip install --upgrade pip
else
  echo "✗ neither uv nor pip is available in this environment." >&2
  echo "  Install uv (https://docs.astral.sh/uv/) or add pip with:" >&2
  echo "    python -m ensurepip --upgrade   # needs the python3-venv system package" >&2
  exit 1
fi

# Build backend + tools installed into THIS environment so the install below can
# run with --no-build-isolation (no throwaway build venv on every rebuild).
#
# Deliberately NOT via vcpkg: the wheel needs only pybind11 (this pip package)
# and Eigen (system libeigen3-dev). Routing it through the vcpkg toolchain drags
# in vcpkg's own python port, whose find_package(Python) wrapper then fights the
# venv interpreter ("missing: Development.Module"). scripts/make.sh keeps vcpkg
# for the full C++ build, which does not touch pybind11.
#
# No pip `ninja` (issue #439): one ninja for the repository, the system's
# (apt ninja-build, as in CI and the Docker images). The pip one was a newer
# version whose build log the system ninja deletes on sight, and the reverse,
# so every build after a switch rebuilt the whole library.
#
# scikit-build-core below 1.1.2 (#842): since that version, a build directory
# listed in SKBUILD_EDITABLE_SKIP makes the import fail instead of skipping the
# rebuild (the check at the end of this script).
"${PIP[@]}" install \
  "scikit-build-core>=0.10.2,<1.1.2" \
  "pybind11>=3.0.1" \
  "cmake>=3.20"
if "${PIP[@]}" show ninja >/dev/null 2>&1; then
  if [[ "${PIP[0]}" == uv ]]; then uv pip uninstall ninja; else "${PIP[@]}" uninstall -y ninja; fi
fi
if ! command -v ninja >/dev/null; then
  echo "ninja not found: sudo apt-get install ninja-build" >&2
  exit 1
fi

# Point CMake at the pip pybind11's config package explicitly (no vcpkg to
# provide it, and scikit-build-core does not add it on its own).
CONFIG_ARGS=()
PYBIND11_CMAKE_DIR="$(python -m pybind11 --cmakedir 2>/dev/null || true)"
if [[ -n "$PYBIND11_CMAKE_DIR" ]]; then
  CONFIG_ARGS+=("--config-settings=cmake.define.pybind11_DIR=$PYBIND11_CMAKE_DIR")
fi

# GPU backend (blueprint/wp/19-gpu.md): QM_ENABLE_CUDA=1 scripts/dev_install.sh.
# g++-13 as nvcc's host compiler: CUDA 12.4 rejects gcc 14.
if [[ "${QM_ENABLE_CUDA:-0}" == "1" ]]; then
  CONFIG_ARGS+=("--config-settings=cmake.define.QM_ENABLE_CUDA=ON"
                "--config-settings=cmake.define.CMAKE_CUDA_ARCHITECTURES=70"
                "--config-settings=cmake.define.CMAKE_CUDA_HOST_COMPILER=${QM_CUDA_HOST_COMPILER:-g++-13}")
fi

# Editable install. editable.rebuild (pyproject.toml) makes `import quantmodeling`
# re-run `cmake --build build/pypkg` when sources change.
"${PIP[@]}" install --no-build-isolation -ve . "${CONFIG_ARGS[@]}"

# The import without a rebuild, which CLAUDE.md documents (#842).
if ! SKBUILD_EDITABLE_SKIP="$ROOT_DIR/build/pypkg" python -c 'import quantmodeling'; then
  echo "✗ quantmodeling is installed, but does not import with SKBUILD_EDITABLE_SKIP." >&2
  exit 1
fi

echo
echo "quantmodeling installed editable."
echo "  -> 'import quantmodeling' now recompiles only changed C++ files."
