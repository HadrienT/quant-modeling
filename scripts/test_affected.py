#!/usr/bin/env python3
"""Run the tests a change can affect, not all of them.

Three levels (CLAUDE.md, "Tests: three levels"):

  level 1, while developing (default): the C++ tests whose sources depend on a
      changed file (Ninja's recorded dependencies, plus the header named like a
      changed .cpp; for a src/ .cpp the pricer registry reaches, every test
      that includes pricers/registry.hpp, see below) or that read a changed
      data file at run time (a directory CMakeLists.txt hands them in a *_DIR
      definition: the script library, tests/data), the GPU tests only when
      the change reaches them (all of them when it reaches src/gpu/ or the
      compiled-script kernel), the API tests that import a changed module (all of them when none does, as for a
      router), and the front end's typecheck, lint, format and vitest when web/ changed;
  level 2, before opening a PR (--pr): the whole CPU suite, with the `long`
      label (suites named *Long: full-resolution twins of tests the CI runs
      coarser, #733; levels 1 and 3 leave them out), the whole GPU suite
      when the change reaches the CUDA code (the CI has no GPU), the whole
      pytest when the API, the bindings or the library changed;
  level 3, the CI: everything but the GPU and the `long` label.

    scripts/test_affected.py [--pr] [--base origin/main] [--build-dir build-cuda]
                             [--range A..B | --files F...] [--dry-run]
                             [--verbose]

The registry rule (issue #546): a test that prices through default_registry()
reaches adapters and engines whose headers it never includes, so their
recorded dependencies miss it. A changed src/ .cpp is "reached by the
registry" when it is in the closure of src/pricers/registry.cpp under "a .cpp
is reached when an object already reached was compiled with a header of the
same name" (registry.cpp -> adapters/equity_quanto.hpp ->
adapters/equity_quanto.cpp -> engines/tree/trinomial.hpp ->
engines/tree/trinomial.cpp, ...), read from the library objects' Ninja
dependencies; any .cpp under src/pricers/ counts too. It over-selects a
little (a header named like a .cpp it does not declare, a header included but
not called), never under-selects along that chain, and leaves out the
library parts the registry never includes (src/risk, the xVA engines, the
calibrations), so a change there selects as before.

--range lists the files changed by a commit range instead of the working tree
against --base (to check what a past change would have run); --dry-run prints
the selection without building or running. The C++ selection reads the
dependencies of an up-to-date build: the script builds the test targets first.

Output (issue #434): the build, ctest, pytest and the front end's checks write
their whole output to a log, <build dir>/test-runs/<timestamp>.log (latest.log
points at the newest; scripts/test_watch.py follows it from another
terminal), and the terminal gets one line per step as it ends:

    == CPU suite (all): 1638 passed, 0 failed, 3 skipped, 1 min 34 s
    == GPU suite (all): 114 passed, 1 failed, exit 8, 29 min 00 s
       FAILED GpuExposureTest.CvaMatchesCpu (Failed)
         <that test's whole output>
    full log: build-cuda/test-runs/20261204-173200.log
    result: FAILED (GPU suite (all)), exit 8

Every failure is printed in full, never cut: a failed test's whole output, a
failed build's compiler messages, the type checker's or the linter's whole
report. A step that fails without a failure this script can read prints its
whole output (less ctest's lines for tests that passed). --verbose streams
every step's output to the terminal as well, as the script used to.
The exit status is the first failing step's, 0 when everything passed.
"""

from __future__ import annotations

import argparse
import io
import os
import re
import signal
import subprocess
import sys
import time
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
from typing import TextIO

ROOT = Path(__file__).resolve().parent.parent
TEST_RE = re.compile(r"^\s*TEST(?:_F|_P)?\(\s*(\w+)\s*,", re.MULTILINE)

# A change to these files can affect any C++ test: run them all.
CPP_GLOBAL = ("CMakeLists.txt", "CMakePresets.json", "vcpkg.json", "cmake/")
DATA_DIR_RE = re.compile(r'(QM_\w+_DIR)="\$\{PROJECT_SOURCE_DIR\}/([^"]+)"')


def data_dirs() -> dict[str, str]:
    """The directories the C++ tests read at run time, by the definition
    CMakeLists.txt passes them in (QM_PRODUCT_LIBRARY_DIR -> the script
    library): no compiler dependency records them, so a change there is
    found by the macro's name instead."""
    text = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    return {
        m.group(1): m.group(2).rstrip("/") + "/" for m in DATA_DIR_RE.finditer(text)
    }


def data_readers(changed: list[str]) -> set[str]:
    """The files under tests/ (sources and their helper headers) that name
    the definition of a directory holding a changed file."""
    macros = [
        macro
        for macro, folder in data_dirs().items()
        if any(c.startswith(folder) for c in changed)
    ]
    if not macros:
        return set()
    readers = set()
    for f in (ROOT / "tests").rglob("*"):
        if f.suffix in (".cpp", ".hpp", ".h", ".cu") and f.is_file():
            text = f.read_text(encoding="utf-8", errors="replace")
            if any(m in text for m in macros):
                readers.add(str(f))
    return readers


def run(cmd: list[str], **kw) -> subprocess.CompletedProcess:
    return subprocess.run(
        cmd, cwd=ROOT, text=True, encoding="utf-8", capture_output=True, **kw
    )


def changed_files(base: str, rng: str | None) -> list[str]:
    if rng:
        out = run(["git", "diff", "--name-only", rng]).stdout.split()
        return sorted(set(out))
    mb = run(["git", "merge-base", "HEAD", base]).stdout.strip() or base
    tracked = run(["git", "diff", "--name-only", mb]).stdout.split()
    untracked = run(
        ["git", "ls-files", "--others", "--exclude-standard"]
    ).stdout.split()
    return sorted(set(tracked) | set(untracked))


class NinjaError(RuntimeError):
    """The build directory's ninja cannot be used safely: missing, or it
    found a build log another ninja version wrote (issue #439)."""


MAKE_PROGRAM_RE = re.compile(r"^CMAKE_MAKE_PROGRAM:\w+=(.+)$", re.MULTILINE)
# Ninja 1.12 meets 1.13's log (v7): "build log version is too new; starting
# over", and it deletes the log, so the next build rebuilds everything. Any
# "build log version" warning means two ninjas share this build directory.
LOG_VERSION_RE = re.compile(r"build log version", re.IGNORECASE)


def make_program(build: Path) -> str:
    """The ninja the build directory was configured with (CMakeCache.txt's
    CMAKE_MAKE_PROGRAM), the one `cmake --build` runs: never the one PATH
    finds first, which can be another version (issue #439)."""
    cache = build / "CMakeCache.txt"
    if not cache.is_file():
        raise NinjaError(f"{cache} not found: configure {build.name} first")
    m = MAKE_PROGRAM_RE.search(cache.read_text(encoding="utf-8", errors="replace"))
    if not m:
        raise NinjaError(f"no CMAKE_MAKE_PROGRAM in {cache}")
    program = m.group(1).strip()
    if not Path(program).is_file():
        raise NinjaError(
            f"{build.name} was configured with {program}, which no longer exists: "
            f"reconfigure it with `cmake -S . -B {build.name} "
            "-DCMAKE_MAKE_PROGRAM=/usr/bin/ninja`"
        )
    return program


def ninja(build: Path, *args: str) -> subprocess.CompletedProcess:
    """Run the build directory's own ninja; a build log warning is an error."""
    proc = run([make_program(build), "-C", str(build), *args])
    bad = [l for l in proc.stderr.splitlines() if LOG_VERSION_RE.search(l)]
    if bad:
        raise NinjaError(
            f"{bad[0].strip()} -- another ninja version wrote {build.name}/.ninja_log "
            "(issue #439): use only the CMAKE_MAKE_PROGRAM of its CMakeCache.txt"
        )
    return proc


def ninja_deps(build: Path, target: str) -> set[str]:
    """Absolute paths a target's object was built from (`ninja -t deps`)."""
    out = ninja(build, "-t", "deps", target).stdout
    return {line.strip() for line in out.splitlines()[1:] if line.startswith("    ")}


def ninja_deps_many(build: Path, targets: list[str]) -> dict[str, set[str]]:
    """`ninja_deps` for several objects in one call: {object: its deps}."""
    deps: dict[str, set[str]] = {}
    current: set[str] | None = None
    for line in ninja(build, "-t", "deps", *targets).stdout.splitlines():
        if line.startswith("    "):
            if current is not None:
                current.add(line.strip())
        elif ": #deps" in line:
            current = deps.setdefault(line.split(": #deps", 1)[0], set())
        else:
            current = None
    return deps


EXPLAIN_RE = re.compile(r"^ninja explain: (.*)$")
PLANNED_RE = re.compile(r"^\[\d+/(\d+)\]")


def build_plan(build: Path, targets: list[str], shown: int = 10) -> list[str]:
    """What the build is about to do and why (`ninja -n -d explain`), for the
    log: the number of planned steps and the first reasons, so that an
    unexpected rebuild says why (issue #439)."""
    proc = ninja(build, "-n", "-d", "explain", *targets)
    planned = 0
    for line in proc.stdout.splitlines():
        m = PLANNED_RE.match(line)
        if m:
            planned = int(m.group(1))
    reasons = []
    for line in proc.stderr.splitlines():
        m = EXPLAIN_RE.match(line)
        # "X is dirty" lines only repeat the cause given above them.
        if m and not m.group(1).endswith(" is dirty"):
            reasons.append(m.group(1))
    out = [f"ninja plans {planned} step(s)"]
    out += [f"  {r}" for r in reasons[:shown]]
    if len(reasons) > shown:
        out.append(f"  ... and {len(reasons) - shown} more reason(s)")
    return out


def test_objects(build: Path, target_dir: str) -> dict[str, str]:
    """{test source (repo-relative): its object} for one test executable."""
    objs = {}
    d = build / "CMakeFiles" / target_dir
    for obj in d.rglob("*.cpp.o"):
        rel = obj.relative_to(build).as_posix()
        src = obj.relative_to(d).as_posix()[: -len(".o")]
        objs[src] = rel
    return objs


def suites_of(sources: list[str]) -> list[str]:
    names = set()
    for s in sources:
        p = ROOT / s
        if p.exists():
            names.update(
                TEST_RE.findall(p.read_text(encoding="utf-8", errors="replace"))
            )
    return sorted(names)


def suite_filter(suites: list[str]) -> str:
    """The ctest -R pattern for these gtest suites. A value-parameterised
    suite's tests are named Instantiation/Suite.Test/Param, hence the
    optional prefix."""
    return r"^([^./]+/)?(" + "|".join(suites) + r")\."


def paired_headers(src_cpp: str) -> set[str]:
    """src/x/y.cpp -> the library headers named y.hpp (its declarations)."""
    stem = Path(src_cpp).stem
    return {p.as_posix() for p in (ROOT / "include").rglob(f"{stem}.hpp")}


REGISTRY_CPP = "src/pricers/registry.cpp"
REGISTRY_HPP = "include/quantModeling/pricers/registry.hpp"
_registry_reach: dict[Path, set[str]] = {}


def registry_reach(build: Path) -> set[str]:
    """The library sources (repo-relative) the pricer registry can call
    (issue #546): src/pricers/registry.cpp, then, as long as the set grows,
    every src/ .cpp named like a header one of them was compiled with
    (equity_quanto.hpp in registry.cpp's deps -> adapters/equity_quanto.cpp,
    whose deps name tree/trinomial.hpp -> engines/tree/trinomial.cpp, ...).
    A test that prices through default_registry() reaches all of these
    without including their headers."""
    if build in _registry_reach:
        return _registry_reach[build]
    lib = build / "CMakeFiles" / "quantModeling.dir"
    objects = {}  # source -> object, for the sources that still exist
    for obj in lib.rglob("*.cpp.o"):
        src = obj.relative_to(lib).as_posix()[: -len(".o")]
        if (ROOT / src).is_file():
            objects[src] = obj.relative_to(build).as_posix()
    reach: set[str] = set()
    if REGISTRY_CPP in objects:
        deps = ninja_deps_many(build, sorted(objects.values()))
        by_stem: dict[str, set[str]] = {}
        for src in objects:
            by_stem.setdefault(Path(src).stem, set()).add(src)
        prefixes = (str(ROOT / "include") + "/", str(ROOT / "src") + "/")
        reach = {REGISTRY_CPP}
        todo = [REGISTRY_CPP]
        while todo:
            for h in deps.get(objects[todo.pop()], ()):
                if not h.startswith(prefixes) or not h.endswith((".hpp", ".h")):
                    continue
                for src in by_stem.get(Path(h).stem, ()):
                    if src not in reach:
                        reach.add(src)
                        todo.append(src)
    _registry_reach[build] = reach
    return reach


def affected_tests(
    build: Path, target_dir: str, changed: list[str]
) -> tuple[list[str], bool]:
    """(test sources to run, run-all) for one test executable."""
    if any(c == g or c.startswith(g) for c in changed for g in CPP_GLOBAL):
        return [], True
    absolute = {str(ROOT / c) for c in changed}
    for c in changed:
        if c.startswith("src/") and c.endswith((".cpp", ".cu")):
            absolute |= paired_headers(c)
    # A library source the registry reaches: every test that includes
    # pricers/registry.hpp, directly or not, may price through it (#546).
    sources = [c for c in changed if c.startswith("src/") and c.endswith(".cpp")]
    # A source under src/pricers/ counts even before it has an object (a new
    # adapter).
    if any(c.startswith("src/pricers/") for c in sources) or (
        sources and any(c in registry_reach(build) for c in sources)
    ):
        absolute.add(str(ROOT / REGISTRY_HPP))
    # A test that reads a changed data file, itself or through a header.
    absolute |= data_readers(changed)
    picked = []
    for src, obj in sorted(test_objects(build, target_dir).items()):
        if (
            src in changed
            or str(ROOT / src) in absolute
            or ninja_deps(build, obj) & absolute
        ):
            picked.append(src)
    return picked, False


def reaches_kernels(build: Path, changed: list[str]) -> bool:
    """Whether the change reaches the CUDA code itself (src/gpu, the
    compiled-script kernel): then every GPU test may move."""
    if any(c.startswith("src/gpu/") for c in changed):
        return True
    if not (build / "CMakeFiles" / "quantModeling.dir" / "src" / "gpu").exists():
        return False
    absolute = {str(ROOT / c) for c in changed}
    for c in changed:
        if c.startswith("src/") and c.endswith((".cpp", ".cu")):
            absolute |= paired_headers(c)
    gpu_dir = build / "CMakeFiles" / "quantModeling.dir" / "src" / "gpu"
    targets = [o.relative_to(build).as_posix() for o in gpu_dir.glob("*.o")]
    targets.append("qm_script_jit_kernel.fatbin")
    return any(ninja_deps(build, t) & absolute for t in targets)


def prune_kernel_cache(build: Path, console: "Console") -> None:
    """Before the GPU suite, the kernel cache's clean-up (issue #620): the
    cubins of older builds of the embedded script kernel that nothing read
    for a week are removed, and a cold cache is announced -- every script
    test then compiles its kernels again, which multiplies the suite's
    time by about five."""
    tool = build / "qm_kernel_cache"
    if not tool.exists():
        return
    r = run([str(tool), "prune", "7"])
    for line in r.stdout.splitlines():
        console.say(f"GPU: {line}")


def script_tests(changed: list[str]) -> set[str]:
    """The tests of the repository's scripts (scripts/tests/) a change
    reaches: a changed test itself, for scripts/<name>.py the tests named
    test_<name>*.py or that load "<name>", all of them when a helper of the
    test directory changed."""
    folder = ROOT / "scripts" / "tests"
    if not folder.is_dir():
        return set()
    every = {t.relative_to(ROOT).as_posix() for t in folder.glob("test_*.py")}
    picked = set()
    for c in changed:
        p = Path(c)
        if c.startswith("scripts/tests/"):
            if p.name.startswith("test_") and p.suffix == ".py":
                picked.add(c)
            elif p.suffix == ".py":  # conftest, helpers
                picked |= every
        elif c.startswith("scripts/") and p.suffix == ".py" and len(p.parts) == 2:
            picked |= {
                t.relative_to(ROOT).as_posix()
                for t in folder.glob("test_*.py")
                if t.name.startswith(f"test_{p.stem}")
                or f'"{p.stem}"' in t.read_text(encoding="utf-8", errors="replace")
            }
    return {t for t in picked if (ROOT / t).exists()}


def python_selection(changed: list[str], level2: bool) -> tuple[list[str], bool]:
    """(API test files, run-all)."""
    api = [c for c in changed if c.startswith("api/")]
    library = [c for c in changed if c.startswith(("src/", "include/", "bindings/"))]
    if level2 and (api or library):
        return [], True
    if any(c.startswith("bindings/") for c in changed):
        return [], True
    tests = ROOT / "api" / "tests"
    picked = set(script_tests(changed))
    if any(c.startswith(("validation/", "docs/validation/")) for c in changed):
        picked.add("api/tests/test_validation_files.py")
    for c in api:
        p = Path(c)
        if (
            c.startswith("api/tests/")
            and p.name.startswith("test_")
            and p.suffix == ".py"
        ):
            picked.add(c)
            continue
        if c.startswith("api/tests/"):  # conftest, fixtures: everything
            return [], True
        if p.suffix != ".py":
            continue
        module = ".".join(p.with_suffix("").parts[1:])  # app.routers.pricing
        short = p.stem
        pat = re.compile(
            rf"(from\s+{re.escape(module)}\s+import|import\s+{re.escape(module)}\b|"
            rf"from\s+{re.escape('.'.join(module.split('.')[:-1]))}\s+import\s+[^\n]*\b{short}\b)"
        )
        hits = {
            t.relative_to(ROOT).as_posix()
            for t in tests.rglob("test_*.py")
            if t.name.startswith(f"test_{short}")
            or pat.search(t.read_text(encoding="utf-8", errors="replace"))
        }
        if not hits:
            # No test imports it (a router reached through the app's client):
            # every API test may.
            return [], True
        picked |= hits
    return sorted(picked), False


# ---------------------------------------------------------------------------
# Running the steps: whole output to the log, a compact report to the terminal
# ---------------------------------------------------------------------------

ANSI_RE = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]")
KEEP_LOGS = 50  # runs kept in <build dir>/test-runs (a --pr run is ~370 KB)
INDENT = "     "  # a failure's output, under its "FAILED" line


@dataclass
class Step:
    name: str
    kind: str  # build, ctest, pytest, vitest, tsc, eslint, prettier: how to read its output
    cmd: list[str]


@dataclass
class Failure:
    title: str  # "FAILED Suite.Test (Failed)"; empty for a block of output alone
    output: list[str]  # printed in full under the title


@dataclass
class Outcome:
    counts: str  # "1638 passed, 0 failed, 3 skipped", "ok, 4 warnings"
    failures: list[Failure]


def duration(seconds: float) -> str:
    s = int(round(seconds))
    if s < 60:
        return f"{s} s"
    if s < 3600:
        return f"{s // 60} min {s % 60:02d} s"
    return f"{s // 3600} h {s % 3600 // 60:02d} min"


def trim(lines: list[str]) -> list[str]:
    """Without the blank lines at both ends."""
    lo, hi = 0, len(lines)
    while lo < hi and not lines[lo].strip():
        lo += 1
    while hi > lo and not lines[hi - 1].strip():
        hi -= 1
    return lines[lo:hi]


# ctest --output-on-failure prints each failed test's output right under its
# result line, up to the next line ctest prints itself. A parametrized test's
# name can hold spaces, even dots ('Suite.Test/"a ... b"'), so it ends at the
# last run of dots, which ctest makes at least three long.
CTEST_RESULT_RE = re.compile(
    r"^\s*\d+/\d+ Test\s+#\d+: (.+) \.{3,}\s*(?:\*\*\*)?(.*?)\s+[\d.]+ sec\s*$"
)
CTEST_OWN_RE = re.compile(
    r"^\s*Start\s+\d+: |^\s*\d+/\d+ Test\s+#|^\d+% tests passed|^Total Test time|"
    r"^The following tests|^Label Time Summary|^No tests were found|"
    r"^Errors while running CTest"
)
CTEST_LISTED_RE = re.compile(r"^\s*\d+ - (.+) \((.+?)\)\s*$")
CTEST_TOTAL_RE = re.compile(r"^\d+% tests passed(?:, \d+ tests? failed)? out of (\d+)")


def ctest_name(name: str) -> str:
    # CMake 3.31 with gtest 1.18 leaves the comment of --gtest_list_tests in the
    # name: "Suite.Test/Case  # GetParam() = 72-byte object <E0-78 ...>" (#834).
    return name.split("  # GetParam() = ", 1)[0]


def ctest_passed(status: str) -> bool:
    return status == "Passed"


def ctest_disabled(status: str) -> bool:
    # A DISABLED_ gtest or a test with the DISABLED property: ctest leaves it
    # out of its "out of N" total, unlike a skipped test (#731).
    return status.startswith("Not Run (Disabled)")


def ctest_skipped(status: str) -> bool:
    return status.startswith("Skipped") or ctest_disabled(status)


def parse_ctest(lines: list[str], rc: int) -> Outcome:
    status: dict[str, str] = {}
    output: dict[str, list[str]] = {}
    listed: list[tuple[str, str]] = []  # "The following tests FAILED:"
    current = None
    in_list = False
    total = None
    no_tests = False
    for line in lines:
        if m := CTEST_RESULT_RE.match(line):
            name, st = ctest_name(m.group(1)), m.group(2)
            status[name] = st
            current = None if ctest_passed(st) or ctest_skipped(st) else name
            if current:
                output[current] = []
            in_list = False
            continue
        if CTEST_OWN_RE.match(line):
            current = None
            in_list = line.startswith("The following tests FAILED")
            no_tests = no_tests or line.startswith("No tests were found")
            if m := CTEST_TOTAL_RE.match(line):
                total = int(m.group(1))
            continue
        if current:
            output[current].append(line)
        elif in_list:
            if m := CTEST_LISTED_RE.match(line):
                listed.append((ctest_name(m.group(1)), m.group(2)))
            else:
                in_list = False
    failed = list(listed)
    seen = {n for n, _ in failed}
    failed += [
        (n, st)
        for n, st in status.items()
        if n not in seen and not ctest_passed(st) and not ctest_skipped(st)
    ]
    passed = sum(ctest_passed(st) for st in status.values())
    disabled = sum(ctest_disabled(st) for st in status.values())
    skipped = sum(ctest_skipped(st) for st in status.values()) - disabled
    if no_tests:
        counts = "no test matched the selection"
    else:
        counts = f"{passed} passed, {len(failed)} failed"
        if skipped:
            counts += f", {skipped} skipped"
        if disabled:
            counts += f", {disabled} disabled"
        # ctest's total counts the skipped tests but not the disabled ones.
        read = passed + len(failed) + skipped
        if total is not None and total != read:
            counts += (
                f" (ctest counted {total}: "
                f"{total - read} result(s) unread, see the log)"
            )
    failures = [
        Failure(f"FAILED {n} ({why})", trim(output.get(n, []))) for n, why in failed
    ]
    if rc != 0 and not failures:
        # Failed without a failed test: say what ctest said, less the tests
        # that passed.
        kept = [
            l
            for l in lines
            if not re.match(r"^\s*Start\s+\d+: ", l)
            and not (
                (m := CTEST_RESULT_RE.match(l))
                and (ctest_passed(m.group(2)) or ctest_skipped(m.group(2)))
            )
        ]
        failures = [Failure("output (no failed test named in it):", trim(kept))]
    return Outcome(counts, failures)


PYTEST_FINAL_RE = re.compile(
    r"^=*\s*((?:\d+ [a-z]+|no tests ran)(?:, \d+ [a-z]+)*) in [\d.]+s\b"
)
PYTEST_SECTION_RE = re.compile(r"^=+ (.+?) =+$")
PYTEST_KEPT = ("ERRORS", "FAILURES", "short test summary info")


def parse_pytest(lines: list[str], rc: int) -> Outcome:
    final = None
    for line in reversed(lines):
        if m := PYTEST_FINAL_RE.match(line):
            final = line
            n = {
                word.rstrip("s") if word in ("errors", "warnings") else word: int(k)
                for k, word in re.findall(r"(\d+) ([a-z]+)", m.group(1))
            }
            break
    if final is None:
        counts = "no pytest summary line"
    else:
        counts = f"{n.get('passed', 0)} passed, {n.get('failed', 0)} failed"
        for key, label in (
            ("error", "error(s)"),
            ("skipped", "skipped"),
            ("xfailed", "xfailed"),
            ("xpassed", "xpassed"),
            ("deselected", "deselected"),
        ):
            if n.get(key):
                counts += f", {n[key]} {label}"
    # The failures' sections in full (tracebacks, then the short summary),
    # not the warnings summary between them.
    detail: list[str] = []
    titles: list[str] = []
    keep = False
    in_short = False
    for line in lines:
        if m := PYTEST_SECTION_RE.match(line):
            keep = m.group(1) in PYTEST_KEPT
            in_short = m.group(1) == "short test summary info"
        if keep and line is not final:
            detail.append(line)
            if in_short and line.startswith(("FAILED ", "ERROR ")):
                titles.append(line)
    failures = [Failure(t, []) for t in titles]
    if detail:
        failures.append(Failure("", trim(detail)))
    elif rc != 0:
        failures.append(Failure("output (no failure section in it):", trim(lines)))
    return Outcome(counts, failures)


VITEST_TESTS_RE = re.compile(r"^\s*Tests\s+(.+?)\s+\(\d+\)\s*$")
VITEST_FILES_RE = re.compile(r"^\s*Test Files\s+(.+?)\s+\(\d+\)\s*$")
VITEST_ERRORS_RE = re.compile(r"^\s*Errors\s+(\d+) errors?")
VITEST_BANNER_RE = re.compile(r"^⎯+ (Failed Tests|Failed Suites|Unhandled Errors?)\b")


def parse_vitest(lines: list[str], rc: int) -> Outcome:
    tests = files = None
    errors = 0
    start = end = None
    for i, line in enumerate(lines):
        if start is None and VITEST_BANNER_RE.match(line):
            start = i
        elif m := VITEST_FILES_RE.match(line):
            files = dict(
                (w, int(k)) for k, w in re.findall(r"(\d+) ([a-z]+)", m.group(1))
            )
            end = end if end is not None else i
        elif m := VITEST_TESTS_RE.match(line):
            tests = dict(
                (w, int(k)) for k, w in re.findall(r"(\d+) ([a-z]+)", m.group(1))
            )
        elif m := VITEST_ERRORS_RE.match(line):
            errors = int(m.group(1))
    if tests is None:
        counts = "no vitest summary line"
    else:
        counts = f"{tests.get('passed', 0)} passed, {tests.get('failed', 0)} failed"
        for key in ("skipped", "todo"):
            if tests.get(key):
                counts += f", {tests[key]} {key}"
    if files and files.get("failed") and not (tests or {}).get("failed"):
        counts += f", {files['failed']} test file(s) failed"
    if errors:
        counts += f", {errors} error(s)"
    failures: list[Failure] = []
    if start is not None:
        detail = trim(lines[start : end if end is not None and end > start else None])
        failures = [
            Failure("FAILED " + m.group(1).strip(), [])
            for l in detail
            if (m := re.match(r"^\s*FAIL\s+(.+)$", l))
        ]
        failures.append(Failure("", detail))
    elif rc != 0:
        failures = [Failure("output (no failure section in it):", trim(lines))]
    return Outcome(counts, failures)


def parse_tsc(lines: list[str], rc: int) -> Outcome:
    errors = sum(bool(re.search(r"\berror TS\d+:", l)) for l in lines)
    if rc == 0:
        return Outcome("ok", [])
    return Outcome(f"{errors} error(s)", [Failure("", trim(lines))])


def parse_prettier(lines: list[str], rc: int) -> Outcome:
    files = [
        l.split("]", 1)[1].strip()
        for l in lines
        if l.startswith("[warn] ") and not l.startswith("[warn] Code style")
    ]
    if rc == 0:
        return Outcome("ok", [])
    return Outcome(
        f"{len(files)} file(s) not formatted (npm --prefix web run format)",
        [Failure("", trim(lines))],
    )


ESLINT_RE = re.compile(r"✖ (\d+) problems? \((\d+) errors?, (\d+) warnings?\)")


def parse_eslint(lines: list[str], rc: int) -> Outcome:
    found = next((m for l in lines if (m := ESLINT_RE.search(l))), None)
    errors, warnings = (int(found.group(2)), int(found.group(3))) if found else (0, 0)
    if rc == 0:
        return Outcome("ok" + (f", {warnings} warning(s)" if warnings else ""), [])
    return Outcome(
        f"{errors} error(s), {warnings} warning(s)", [Failure("", trim(lines))]
    )


NINJA_STATUS_RE = re.compile(r"^\[\d+/\d+\] ")


def parse_build(lines: list[str], rc: int) -> Outcome:
    steps = sum(bool(NINJA_STATUS_RE.match(l)) for l in lines)
    if rc == 0:
        if any("ninja: no work to do" in l for l in lines):
            return Outcome("up to date", [])
        return Outcome(f"ok, {steps} step(s)", [])
    # Ninja prints a command's output under its "[n/m] ..." status line, and
    # a failed command's under "FAILED: <target>" (its command line, then
    # every message the compiler gave, up to the next status line). Those
    # blocks are the failure, whole; the warnings of the commands that
    # succeeded are not.
    blocks: list[list[str]] = []
    ninja: list[str] = []
    current = None
    for l in lines:
        if NINJA_STATUS_RE.match(l):
            current = None
        elif l.startswith("FAILED: "):
            current = [l]
            blocks.append(current)
        elif l.startswith("ninja: "):
            current = None
            if not l.startswith("ninja: build stopped"):
                ninja.append(l)
        elif current is not None:
            current.append(l)
    if blocks:
        failures = [Failure(b[0], trim(b[1:])) for b in blocks]
        if ninja:
            failures.append(Failure("", ninja))
        return Outcome(f"{len(blocks)} command(s) failed", failures)
    # No failed command (CMake could not configure, a target is unknown):
    # everything but the status lines.
    kept = [l for l in lines if not NINJA_STATUS_RE.match(l)]
    return Outcome("FAILED", [Failure("", trim(kept))])


PARSERS = {
    "build": parse_build,
    "ctest": parse_ctest,
    "pytest": parse_pytest,
    "vitest": parse_vitest,
    "tsc": parse_tsc,
    "eslint": parse_eslint,
    "prettier": parse_prettier,
}


def report(step: Step, lines: list[str], rc: int, seconds: float) -> list[str]:
    """The step's lines of the summary: one line, then every failure in full."""
    outcome = PARSERS[step.kind](lines, rc)
    head = f"== {step.name}: {outcome.counts}"
    if rc != 0:
        head += f", exit {rc}"
    out = [f"{head}, {duration(seconds)}"]
    for f in outcome.failures:
        if f.title:
            out.append("   " + f.title)
        out += [INDENT + l if l.strip() else "" for l in f.output]
    return out


class RunLog:
    """<build dir>/test-runs/<timestamp>.log, the format scripts/test_watch.py
    reads: a "# ... started <iso time> ..." header, the plan ("== step: cmd"),
    each step under "== step", a "# summary" section, "exit <status>"."""

    def __init__(self, build: Path, argv: list[str]):
        runs = build / "test-runs"
        runs.mkdir(parents=True, exist_ok=True)
        stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
        path = runs / f"{stamp}.log"
        k = 1
        while path.exists():
            path = runs / f"{stamp}-{k}.log"
            k += 1
        self.path = path
        self.file = path.open("w", encoding="utf-8")
        tmp = runs / f".latest-{os.getpid()}"
        tmp.unlink(missing_ok=True)
        tmp.symlink_to(path.name)
        os.replace(tmp, runs / "latest.log")
        for old in sorted(runs.glob("2*.log"))[:-KEEP_LOGS]:
            old.unlink(missing_ok=True)
        branch = run(["git", "rev-parse", "--abbrev-ref", "HEAD"]).stdout.strip()
        started = datetime.now().astimezone().isoformat(timespec="seconds")
        self.write(
            f"# test_affected.py {' '.join(argv)} -- started {started} on {branch}"
        )

    def write(self, line: str) -> None:
        self.file.write(line + "\n")
        self.file.flush()

    def shown(self) -> str:
        try:
            return self.path.relative_to(ROOT).as_posix()
        except ValueError:
            return str(self.path)

    def close(self, summary: list[str], status: int) -> None:
        self.write("")
        self.write("# summary")
        for line in summary:
            self.write(line)
        self.write(f"exit {status}")
        self.file.close()


class Console:
    """Where the script's own lines go: the terminal and the log. A terminal
    that goes away (`| head`, a closed ssh session) stops the terminal's
    lines, not the run: the log is still written to its end."""

    def __init__(self, log: RunLog | None, verbose: bool, out: TextIO = sys.stdout):
        self.log, self.verbose, self.out = log, verbose, out
        self.failed: list[str] = []  # the steps that failed, in order
        self.current: str | None = None  # the step running
        self.live = out.isatty() and not verbose  # a "running ..." line to overwrite

    def show(self, text: str, end: str = "\n") -> None:
        """To the terminal only."""
        try:
            self.out.write(text + end)
            self.out.flush()
        except (BrokenPipeError, ValueError):
            self.lose_terminal()

    def lose_terminal(self) -> None:
        if self.out is sys.stdout:
            # Python flushes sys.stdout again on exit: point it at nothing.
            try:
                fd = os.open(os.devnull, os.O_WRONLY)
                os.dup2(fd, sys.stdout.fileno())
                os.close(fd)
            except (OSError, ValueError):
                pass
        self.out = _NullTerminal()
        self.live = False

    def say(self, line: str = "") -> None:
        """To the terminal and to the log."""
        self.show(line)
        if self.log:
            self.log.write(line)

    def note(self, line: str) -> None:
        """To the log; to the terminal only under --verbose or without a log."""
        if self.verbose or not self.log:
            self.show(line)
        if self.log:
            self.log.write(line)

    def running(self, name: str) -> None:
        if self.live:
            self.show(f"   {name} ...", end="")

    def done(self) -> None:
        if self.live:
            self.show("\r\x1b[K", end="")


class _NullTerminal(io.TextIOBase):
    """Where the terminal's lines go once it is gone: nowhere, with no file
    left open (an unclosed /dev/null was a ResourceWarning, #724)."""

    def writable(self) -> bool:
        return True

    def write(self, text: str) -> int:
        return len(text)


def stop(proc: subprocess.Popen) -> None:
    """Stop a step that is still running: SIGTERM, SIGKILL if it lingers.
    It shares the script's process group, so a Ctrl-C or a kill of the group
    reaches its own children (ctest's tests, npm's tsc) directly."""
    if proc.poll() is not None:
        return
    proc.terminate()
    try:
        proc.wait(timeout=10)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()


def interrupt_on(*signums: int) -> None:
    """SIGTERM and SIGHUP end the run as Ctrl-C does: the step stopped, the
    log closed with its summary and "exit 130"."""

    def handler(signum, frame):
        raise KeyboardInterrupt(signal.Signals(signum).name)

    for signum in signums:
        signal.signal(signum, handler)


def run_step(step: Step, console: Console) -> tuple[int, list[str], float]:
    """Run one step: every line to the log as it comes (test_watch.py follows
    it), to the terminal too under --verbose; return (status, lines, time)."""
    assert console.log is not None
    console.note("")
    console.note(f"== {step.name}")
    console.running(step.name)
    start = time.monotonic()
    env = dict(os.environ, PYTHONUNBUFFERED="1")
    try:
        proc = subprocess.Popen(
            step.cmd,
            cwd=ROOT,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=env,
        )
    except OSError as e:  # the program is missing: a failed step, said so
        console.done()
        line = f"cannot run {step.cmd[0]}: {e}"
        console.log.write(line)
        return 127, [line], time.monotonic() - start
    console.current = step.name
    lines: list[str] = []
    try:
        assert proc.stdout is not None
        for raw in proc.stdout:
            if console.verbose:
                console.show(raw, end="")
            line = ANSI_RE.sub("", raw.rstrip("\n").rstrip("\r"))
            lines.append(line)
            console.log.write(line)
        rc = proc.wait()
    except BaseException:
        stop(proc)
        console.done()
        raise
    finally:
        proc.stdout.close()
    console.current = None
    console.done()
    return rc, lines, time.monotonic() - start


def execute(steps: list[Step], console: Console) -> tuple[int, list[str]]:
    """Run the steps in order, each reported as it ends; return (the first
    failing step's status or 0, the summary lines)."""
    status = 0
    summary: list[str] = []
    for step in steps:
        rc, lines, seconds = run_step(step, console)
        part = report(step, lines, rc, seconds)
        for line in part:
            console.show(line)
        summary += part
        if rc != 0:
            status = status or rc
            console.failed.append(step.name)
    return status, summary


def finish(console: Console, summary: list[str], status: int) -> int:
    tail = []
    if console.log:
        tail.append(f"full log: {console.log.shown()}")
    if status == 0:
        tail.append("result: all passed")
    else:
        what = ", ".join(console.failed)
        tail.append(f"result: FAILED ({what}), exit {status}")
    for line in tail:
        console.show(line)
    if console.log:
        console.log.close(summary + tail, status)
    return status


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument(
        "--pr", action="store_true", help="level 2: before opening a pull request"
    )
    ap.add_argument("--base", default="origin/main")
    ap.add_argument(
        "--build-dir",
        default="build-cuda" if (ROOT / "build-cuda").exists() else "build",
    )
    ap.add_argument(
        "--range",
        dest="rng",
        help="files changed by a commit range (A..B) instead of the tree",
    )
    ap.add_argument(
        "--files", nargs="+", help="these files as the change (to check a selection)"
    )
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument(
        "--verbose",
        "-v",
        action="store_true",
        help="stream every step's output to the terminal too (it always goes to the log)",
    )
    ap.add_argument("--jobs", type=int, default=int(os.environ.get("NPROC", "16")))
    argv = sys.argv[1:] if argv is None else argv
    args = ap.parse_args(argv)

    build = ROOT / args.build_dir
    interrupt_on(signal.SIGTERM, signal.SIGHUP)
    # The tools print UTF-8 (vitest's ⎯, eslint's ✖): a terminal that cannot
    # show a character gets a "?", not a crash of the run.
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")
    log = None if args.dry_run else RunLog(build, argv)
    console = Console(log, args.verbose)
    summary: list[str] = []
    try:
        status = plan_and_run(args, build, console, summary)
    except NinjaError as e:
        console.say(f"ninja: {e}")
        console.failed.append("ninja")
        status = 2
    except KeyboardInterrupt:
        where = f" during {console.current}" if console.current else ""
        console.say(f"interrupted{where}")
        console.failed.append(f"interrupted{where}")
        status = 130
    if args.dry_run:
        return status
    return finish(console, summary, status)


def plan_and_run(args, build: Path, console: Console, summary: list[str]) -> int:
    changed = sorted(args.files) if args.files else changed_files(args.base, args.rng)
    data = tuple(data_dirs().values())
    cpp_changed = [
        c
        for c in changed
        if c.startswith(("include/", "src/", "tests/", "cmake/") + data)
        or c in ("CMakeLists.txt", "CMakePresets.json", "vcpkg.json")
    ]
    console.say(
        f"{len(changed)} changed file(s); build dir {args.build_dir}; level {'2 (--pr)' if args.pr else '1'}"
    )

    has_gpu_build = (build / "CMakeFiles" / "quantModeling_gpu_tests.dir").exists()
    # --no-tests=error: a selection that matches no test is a selection bug,
    # not a pass.
    ctest = ["ctest", "--test-dir", args.build_dir, "--no-tests=error"]
    steps: list[Step] = []
    if cpp_changed:
        targets = ["quantModeling_tests"] + (
            ["quantModeling_gpu_tests", "qm_kernel_cache"] if has_gpu_build else []
        )
        if not args.dry_run:
            b = Step(
                f"build ({' '.join(targets)})",
                "build",
                [
                    "cmake",
                    "--build",
                    str(build),
                    "--target",
                    *targets,
                    f"-j{args.jobs}",
                ],
            )
            console.note(f"== {b.name}: {' '.join(b.cmd)}")
            for line in build_plan(build, targets):
                console.note(f"   {line}")
            status, part = execute([b], console)
            summary += part
            if status != 0:
                return status
        cpu_sources, cpu_all = affected_tests(build, "quantModeling_tests.dir", changed)
        if args.pr or cpu_all:
            console.say(
                "CPU: the whole suite ("
                + ("level 2" if args.pr else "a build file changed")
                + ")"
            )
            # The `long` label (suites named *Long, #733): the full-resolution
            # twins of tests the CI runs coarser, run at level 2 only.
            steps.append(
                Step(
                    "CPU suite (all)",
                    "ctest",
                    ctest
                    + [
                        "-LE",
                        "gpu" if args.pr else "gpu|long",
                        f"-j{args.jobs}",
                        "--output-on-failure",
                    ],
                )
            )
        elif cpu_sources:
            suites = suites_of(cpu_sources)
            console.say(
                f"CPU: {len(cpu_sources)} test file(s), {len(suites)} suite(s): {' '.join(cpu_sources)}"
            )
            steps.append(
                Step(
                    "CPU suites",
                    "ctest",
                    ctest
                    + [
                        "-LE",
                        "gpu|long",
                        "-R",
                        suite_filter(suites),
                        f"-j{args.jobs}",
                        "--output-on-failure",
                    ],
                )
            )
        else:
            console.say("CPU: no test depends on the change")
        if has_gpu_build:
            # In series: the cards are shared (and with AgenticEnv's llama-server).
            # The CI has no GPU: what is selected here is never run elsewhere.
            gpu_cmd = ctest + ["-L", "gpu", "-j1", "--output-on-failure"]
            gpu_sources, gpu_all = affected_tests(
                build, "quantModeling_gpu_tests.dir", changed
            )
            selected = gpu_all or reaches_kernels(build, changed) or gpu_sources
            if selected and not args.dry_run:
                prune_kernel_cache(build, console)
            if gpu_all or reaches_kernels(build, changed):
                console.say(
                    "GPU: the change reaches the CUDA code -- the whole GPU suite"
                )
                steps.append(Step("GPU suite (all)", "ctest", gpu_cmd))
            elif gpu_sources:
                suites = suites_of(gpu_sources)
                console.say(
                    f"GPU: {len(gpu_sources)} test file(s): {' '.join(gpu_sources)}"
                )
                steps.append(
                    Step("GPU suites", "ctest", gpu_cmd + ["-R", suite_filter(suites)])
                )
            else:
                console.say("GPU: no GPU test depends on the change")
    py_tests, py_all = python_selection(changed, args.pr)
    python = str(ROOT / ".venv" / "bin" / "python")
    if py_all:
        steps.append(Step("pytest (all)", "pytest", [python, "-m", "pytest", "-q"]))
    elif py_tests:
        console.say(f"pytest: {' '.join(py_tests)}")
        steps.append(
            Step("pytest", "pytest", [python, "-m", "pytest", "-q", *py_tests])
        )

    web = [c for c in changed if c.startswith("web/")]
    if web:
        npm = ["npm", "--prefix", "web", "run", "-s"]
        console.say("web: typecheck, lint, format and vitest")
        steps += [
            Step("web typecheck", "tsc", npm + ["typecheck"]),
            Step("web lint", "eslint", npm + ["lint"]),
            # The CI's web job runs it first: PR #628 failed there alone.
            Step("web format", "prettier", npm + ["format:check"]),
            Step("web tests", "vitest", npm + ["test"]),
        ]

    if not steps:
        console.say("nothing to run")
        return 0
    for s in steps:
        console.note(f"== {s.name}: {' '.join(s.cmd)}")
    if args.dry_run:
        return 0
    status, part = execute(steps, console)
    summary += part
    return status


if __name__ == "__main__":
    sys.exit(main())
