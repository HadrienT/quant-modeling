"""scripts/test_affected.py's report (issue #434): the summary it prints, the
log it writes, the failures it never cuts, and scripts/test_watch.py still
reading that log. The samples in data/ are real outputs (paths replaced)."""

from __future__ import annotations

import importlib.util
import io
import re
import sys
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parents[1]
DATA = Path(__file__).resolve().parent / "data"


def load(name: str):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module  # dataclasses look their module up
    spec.loader.exec_module(module)
    return module


ta = load("test_affected")
tw = load("test_watch")


def sample(name: str) -> list[str]:
    return (DATA / name).read_text(encoding="utf-8").splitlines()


# --------------------------------------------------------------------- ctest


def test_a_failed_ctest_test_comes_with_its_whole_output():
    lines = sample("ctest_one_failure.txt")
    out = ta.parse_ctest(lines, 8)
    assert out.counts.startswith("12 passed, 1 failed, 3 skipped")
    [failure] = out.failures
    assert failure.title == (
        "FAILED Mlmc.MilsteinBeforeTheDatesKeepsTheClosedFormsAndLiftsBeta (Failed)"
    )
    # From gtest's first line to its last, nothing of ctest's own around it.
    assert failure.output[0].startswith("Note: Google Test filter = Mlmc.")
    assert failure.output[-1].strip() == "1 FAILED TEST"
    assert "/repo/tests/testMlmc.cpp:458: Failure" in failure.output
    assert "Expected: false" in failure.output
    assert not any("Start" in l or "Test #" in l for l in failure.output)


def test_ctest_results_it_could_not_read_are_said():
    # The sample is cut from a run of 1526 tests: the counts must not
    # pretend the 1526 were read.
    out = ta.parse_ctest(sample("ctest_one_failure.txt"), 8)
    assert "ctest counted 1526" in out.counts
    assert "1510 result(s) unread" in out.counts


CTEST_CLEAN = """\
Test project /repo/build
      Start  1: A.One
      Start  2: B.Two
1/3 Test  #1: A.One ..........   Passed    0.01 sec
      Start  3: C.Three
2/3 Test  #2: B.Two ..........***Skipped   0.01 sec
3/3 Test  #3: C.Three ........   Passed    0.02 sec

100% tests passed out of 3

Total Test time (real) =   0.05 sec

The following tests did not run:
\t  2 - B.Two (Skipped)
"""


def test_a_clean_ctest_run_is_one_line():
    out = ta.parse_ctest(CTEST_CLEAN.splitlines(), 0)
    assert out.counts == "2 passed, 0 failed, 1 skipped"
    assert out.failures == []


def test_a_disabled_test_is_said_and_not_taken_for_an_unread_result():
    # #731: ctest leaves a "Not Run (Disabled)" test out of its "out of N"
    # total, unlike a skipped one; the sample is a GPU run cut to 7 tests.
    out = ta.parse_ctest(sample("ctest_gpu_disabled.txt"), 0)
    assert out.counts == "6 passed, 0 failed, 1 disabled"
    assert out.failures == []


def test_a_missing_result_beside_a_disabled_test_is_still_said():
    lines = [
        l
        for l in sample("ctest_gpu_disabled.txt")
        if "Test #2274:" not in l  # one result line lost
    ]
    out = ta.parse_ctest(lines, 0)
    assert out.counts == (
        "5 passed, 0 failed, 1 disabled "
        "(ctest counted 6: 1 result(s) unread, see the log)"
    )


CTEST_MIXED = """\
Test project /repo/build
1/5 Test #1: A.One ..........   Passed    0.01 sec
2/5 Test #2: B.Two ..........***Skipped   0.01 sec
3/5 Test #3: C.Three ........***Not Run (Disabled)   0.00 sec
4/5 Test #4: D.Four .........***Failed    0.02 sec
boom
5/5 Test #5: E.Five .........   Passed    0.02 sec

75% tests passed, 1 tests failed out of 4

Total Test time (real) =   0.05 sec

The following tests did not run:
\t  2 - B.Two (Skipped)
\t  3 - C.Three (Disabled)

The following tests FAILED:
\t  4 - D.Four (Failed)
Errors while running CTest
"""


def test_skipped_disabled_and_failed_tests_are_counted_apart():
    out = ta.parse_ctest(CTEST_MIXED.splitlines(), 8)
    assert out.counts == "2 passed, 1 failed, 1 skipped, 1 disabled"
    [failure] = out.failures
    assert failure.title == "FAILED D.Four (Failed)"
    assert failure.output == ["boom"]


def test_a_crash_and_a_timeout_are_failures_with_their_output():
    text = """\
1/3 Test  #1: A.One ..........***Exception: SegFault  0.10 sec
[ RUN      ] A.One
segfault here
      Start  3: C.Three
2/3 Test  #2: B.Two ..........***Timeout 1500.01 sec
[ RUN      ] B.Two
still running
3/3 Test  #3: C.Three ........   Passed    0.02 sec

33% tests passed, 2 tests failed out of 3

The following tests FAILED:
\t  1 - A.One (SEGFAULT)
\t  2 - B.Two (Timeout)
Errors while running CTest
"""
    out = ta.parse_ctest(text.splitlines(), 8)
    assert out.counts == "1 passed, 2 failed"
    assert [f.title for f in out.failures] == [
        "FAILED A.One (SEGFAULT)",
        "FAILED B.Two (Timeout)",
    ]
    assert out.failures[0].output == ["[ RUN      ] A.One", "segfault here"]
    assert out.failures[1].output == ["[ RUN      ] B.Two", "still running"]


def test_the_parameter_in_a_parametrized_tests_name_is_not_its_status():
    # #834: a real run of CMake 3.31.6's ctest on gtest 1.18.0, where every
    # passing test with a "# GetParam()" comment was printed as FAILED.
    out = ta.parse_ctest(sample("ctest_getparam.txt"), 8)
    assert out.counts == "3 passed, 3 failed, 1 skipped, 1 disabled"
    assert [f.title for f in out.failures] == [
        "FAILED Every/P.Runs/Case1 (Failed)",
        "FAILED Every/P.Runs/Case3 (Subprocess aborted)",
        'FAILED Every/S.Reads/"b ... c   Passed 0.01 sec" (Failed)',
    ]
    assert "boom" in out.failures[0].output
    assert "bad" in out.failures[2].output


def test_the_watcher_reads_the_progress_of_parametrized_tests():
    results = [l for l in sample("ctest_getparam.txt") if re.match(r"\s*\d+/8 ", l)]
    assert len(results) == 8 and all(tw.CTEST.match(l) for l in results)


def test_a_selection_that_matches_nothing_is_a_failure_that_says_so():
    text = """\
Test project /repo/build-cuda
No tests were found!!!
Errors while running CTest
Output from these tests are in: /repo/build-cuda/Testing/Temporary/LastTest.log
"""
    out = ta.parse_ctest(text.splitlines(), 8)
    assert out.counts == "no test matched the selection"
    [failure] = out.failures
    assert "No tests were found!!!" in failure.output


def test_a_ctest_failure_without_a_failed_test_prints_all_but_the_passes():
    text = """\
      Start  1: A.One
1/1 Test  #1: A.One ..........   Passed    0.01 sec
CMake Error: something went wrong after the tests
"""
    out = ta.parse_ctest(text.splitlines(), 8)
    [failure] = out.failures
    assert failure.output == ["CMake Error: something went wrong after the tests"]


def test_the_ctest_filter_selects_value_parameterised_suites():
    pattern = re.compile(ta.suite_filter(["SimModelClone", "Mlmc"]))
    assert pattern.search("Mlmc.TheAdaptiveRunReachesItsTarget")
    assert pattern.search(
        "EveryModel/SimModelClone.ClonedAfterInitIsTheSameModel/BlackScholes"
    )
    assert not pattern.search("MlmcGpu.Something")
    assert not pattern.search("Other/MlmcGpu.Something/0")


# -------------------------------------------------------------------- pytest


def test_pytest_failures_and_errors_come_whole_without_the_warnings():
    lines = sample("pytest_failures.txt")
    out = ta.parse_pytest(lines, 1)
    assert out.counts == "2 passed, 1 failed, 1 error(s), 1 skipped"
    titles = [f.title for f in out.failures if f.title]
    assert titles == [
        "FAILED test_x.py::test_bad - AssertionError: nope",
        "ERROR test_x.py::test_err - RuntimeError: fixture boom",
    ]
    detail = out.failures[-1].output
    assert any("RuntimeError: fixture boom" in l for l in detail)
    assert any("assert 1 == 2" in l for l in detail)
    assert not any("DeprecationWarning" in l for l in detail)
    assert not any(" in 0.0" in l for l in detail)  # the count line is the header's


def test_a_pytest_collection_error_is_printed():
    text = """\

==================================== ERRORS ====================================
__________________________ ERROR collecting test_y.py __________________________
ImportError while importing test module 'test_y.py'.
E   ModuleNotFoundError: No module named 'nonexistent_mod'
=========================== short test summary info ============================
ERROR test_y.py
!!!!!!!!!!!!!!!!!!!! Interrupted: 1 error during collection !!!!!!!!!!!!!!!!!!!!
1 error in 0.09s
"""
    out = ta.parse_pytest(text.splitlines(), 2)
    assert out.counts == "0 passed, 0 failed, 1 error(s)"
    assert out.failures[0].title == "ERROR test_y.py"
    assert any("No module named" in l for l in out.failures[-1].output)


def test_a_clean_pytest_run_is_one_line():
    text = "....s. [100%]\n866 passed, 3 skipped, 266 warnings in 193.93s (0:03:13)\n"
    out = ta.parse_pytest(text.splitlines(), 0)
    assert out.counts == "866 passed, 0 failed, 3 skipped"
    assert out.failures == []


# ------------------------------------------------------------------- web


def test_a_vitest_failure_comes_whole():
    out = ta.parse_vitest(sample("vitest_failure.txt"), 1)
    assert out.counts == "9 passed, 1 failed"
    assert out.failures[0].title == "FAILED src/shared/sample.test.ts > tmp > fails"
    detail = out.failures[-1].output
    assert detail[0].startswith("⎯") and "Failed Tests 1" in detail[0]
    assert any("expected { a: 1 } to deeply equal { a: 2 }" in l for l in detail)
    assert any("sample.test.ts:4:38" in l for l in detail)
    assert not any("Test Files" in l for l in detail)


def test_lint_warnings_are_counted_not_printed():
    text = """\
/repo/web/src/x.tsx
  6:14  warning  Fast refresh only works when a file only exports components

✖ 1 problem (0 errors, 1 warning)
"""
    out = ta.parse_eslint(text.splitlines(), 0)
    assert out.counts == "ok, 1 warning(s)"
    assert out.failures == []
    failed = ta.parse_eslint(text.replace("0 errors", "1 error").splitlines(), 1)
    assert failed.counts == "1 error(s), 1 warning(s)"
    assert failed.failures[0].output[0] == "/repo/web/src/x.tsx"


def test_type_errors_are_printed_whole():
    text = [f"src/a{i}.ts(1,1): error TS2322: nope" for i in range(500)]
    out = ta.parse_tsc(text, 2)
    assert out.counts == "500 error(s)"
    assert out.failures[0].output == text


# -------------------------------------------------------------------- build


def test_a_failed_build_keeps_every_compiler_message_and_drops_the_rest():
    # As ninja prints it: status lines, the warnings of a command that
    # succeeded, then a failed command with its whole output.
    warning = [
        "/repo/src/market/essvi.cpp:453:30: warning: conversion may change value",
        "  453 |             mean_w += w[j] / n;",
    ]
    progress = [f"[{i}/900] Building CXX object src/f{i}.cpp.o" for i in range(1, 800)]
    command = "/usr/bin/c++ -c /repo/tests/testX.cpp"
    errors = [
        f"/repo/tests/testX.cpp:{i}:3: error: no member named 'y{i}'"
        for i in range(3000)
    ]
    lines = (
        progress[:400]
        + warning
        + progress[400:]
        + ["FAILED: [code=1] CMakeFiles/t.dir/tests/testX.cpp.o ", command]
        + errors
        + ["[800/900] Building CXX object src/g.cpp.o"]
        + warning
        + ["ninja: build stopped: subcommand failed."]
    )
    out = ta.parse_build(lines, 1)
    assert out.counts == "1 command(s) failed"
    [failure] = out.failures
    assert failure.title == "FAILED: [code=1] CMakeFiles/t.dir/tests/testX.cpp.o "
    # The old script kept the last 4,000 characters; nothing is cut now.
    assert failure.output == [command] + errors


def test_a_build_that_fails_without_a_failed_command_prints_everything_else():
    lines = [
        "[0/1] Re-running CMake...",
        "CMake Error at CMakeLists.txt:12 (find_package):",
        "  Could not find a package configuration file provided by Foo",
        "ninja: error: rebuilding 'build.ninja': subcommand failed",
    ]
    out = ta.parse_build(lines, 1)
    assert out.counts == "FAILED"
    assert out.failures[0].output == lines[1:]


def test_a_build_with_nothing_to_do_says_so():
    assert ta.parse_build(["ninja: no work to do."], 0).counts == "up to date"
    assert ta.parse_build(["[1/2] Building x", "[2/2] Linking y"], 0).counts == (
        "ok, 2 step(s)"
    )


# --------------------------------------------------------- report and log


def test_the_report_line_reads_like_the_issue_asks():
    step = ta.Step("CPU suite (all)", "ctest", [])
    part = ta.report(step, CTEST_CLEAN.splitlines(), 0, 94.2)
    assert part == ["== CPU suite (all): 2 passed, 0 failed, 1 skipped, 1 min 34 s"]
    assert ta.duration(5) == "5 s"
    assert ta.duration(3725) == "1 h 02 min"


def fake_step(name: str, body: str) -> "ta.Step":
    return ta.Step(name, "ctest", [sys.executable, "-c", body])


FAILING_CTEST = r"""
import sys
print("Test project /repo/build")
print("      Start  1: A.One")
print("1/2 Test  #1: A.One ..........***Failed    0.10 sec")
print("\x1b[0;31m[  FAILED  ]\x1b[m A.One")
for i in range(5000):
    print(f"detail line {i}")
print("      Start  2: B.Two")
print("2/2 Test  #2: B.Two ..........   Passed    0.01 sec")
print()
print("50% tests passed, 1 tests failed out of 2")
print()
print("The following tests FAILED:")
print("\t  1 - A.One (Failed)")
print("Errors while running CTest")
sys.exit(8)
"""

PASSING_CTEST = r"""
print("1/1 Test  #1: A.One ..........   Passed    0.01 sec")
print()
print("100% tests passed out of 1")
"""


def run_fake(tmp_path, monkeypatch, steps, verbose=False):
    monkeypatch.setattr(ta, "ROOT", tmp_path)
    log = ta.RunLog(tmp_path / "build", ["--pr"])
    out = io.StringIO()
    console = ta.Console(log, verbose, out)
    console.say("2 changed file(s); build dir build; level 2 (--pr)")
    for s in steps:
        console.note(f"== {s.name}: {' '.join(s.cmd[:1])}")
    status, summary = ta.execute(steps, console)
    status = ta.finish(console, summary, status)
    return status, out.getvalue(), log.path


def test_a_run_prints_its_summary_and_logs_everything(tmp_path, monkeypatch):
    steps = [
        fake_step("CPU suite (all)", FAILING_CTEST),
        fake_step("GPU suite (all)", PASSING_CTEST),
    ]
    status, shown, path = run_fake(tmp_path, monkeypatch, steps)
    assert status == 8
    lines = shown.splitlines()
    # Compact: the selection, one line per step, the failure in full, the end.
    assert lines[0].startswith("2 changed file(s)")
    assert lines[1].startswith("== CPU suite (all): 1 passed, 1 failed, exit 8, ")
    assert lines[2] == "   FAILED A.One (Failed)"
    assert lines[3] == ta.INDENT + "[  FAILED  ] A.One"  # colours stripped
    assert lines[4 : 4 + 5000] == [ta.INDENT + f"detail line {i}" for i in range(5000)]
    assert lines[5004].startswith("== GPU suite (all): 1 passed, 0 failed, ")
    assert lines[5005] == f"full log: {path.relative_to(tmp_path).as_posix()}"
    assert lines[5006] == "result: FAILED (CPU suite (all)), exit 8"
    assert len(lines) == 5007
    assert "Start" not in shown

    log = path.read_text(encoding="utf-8").splitlines()
    assert log[0].startswith("# test_affected.py --pr -- started ")
    assert "== CPU suite (all)" in log and "== GPU suite (all)" in log
    assert "detail line 4999" in log
    assert "2/2 Test  #2: B.Two ..........   Passed    0.01 sec" in log
    assert log[-1] == "exit 8"
    assert (path.parent / "latest.log").resolve() == path


def test_verbose_streams_every_line_too(tmp_path, monkeypatch):
    _, shown, _ = run_fake(
        tmp_path, monkeypatch, [fake_step("CPU suite (all)", PASSING_CTEST)], True
    )
    assert "1/1 Test  #1: A.One ..........   Passed    0.01 sec" in shown
    assert "== CPU suite (all): ctest" not in shown  # the plan, not the step
    assert "== CPU suite (all): /" in shown
    assert shown.rstrip().endswith("result: all passed")


class ClosedTerminal(io.StringIO):
    """A terminal whose reader went away after a few lines (`| head`)."""

    def __init__(self, lines: int):
        super().__init__()
        self.left = lines

    def write(self, text: str) -> int:
        if self.left <= 0:
            raise BrokenPipeError(32, "Broken pipe")
        self.left -= text.count("\n")
        return super().write(text)

    def isatty(self) -> bool:
        return False


def test_a_closed_terminal_does_not_stop_the_run_or_its_log(tmp_path, monkeypatch):
    monkeypatch.setattr(ta, "ROOT", tmp_path)
    log = ta.RunLog(tmp_path / "build", [])
    console = ta.Console(log, False, ClosedTerminal(3))
    steps = [
        fake_step("CPU suite (all)", FAILING_CTEST),
        fake_step("GPU suite (all)", PASSING_CTEST),
    ]
    status, summary = ta.execute(steps, console)
    assert ta.finish(console, summary, status) == 8
    text = log.path.read_text(encoding="utf-8").splitlines()
    assert "== GPU suite (all)" in text  # the second step still ran
    assert "result: FAILED (CPU suite (all)), exit 8" in text
    assert text[-1] == "exit 8"


def test_a_missing_program_is_a_failed_step(tmp_path, monkeypatch):
    steps = [
        ta.Step("web lint", "eslint", ["/nonexistent/npm-434"]),
        fake_step("CPU suite (all)", PASSING_CTEST),
    ]
    status, shown, path = run_fake(tmp_path, monkeypatch, steps)
    assert status == 127
    assert "== web lint: 0 error(s), 0 warning(s), exit 127, 0 s" in shown
    assert "cannot run /nonexistent/npm-434" in shown
    assert "== CPU suite (all): 1 passed, 0 failed" in shown
    assert path.read_text(encoding="utf-8").splitlines()[-1] == "exit 127"


def test_old_logs_are_pruned(tmp_path, monkeypatch):
    runs = tmp_path / "build" / "test-runs"
    runs.mkdir(parents=True)
    for i in range(ta.KEEP_LOGS + 5):
        (runs / f"2020010{i // 10}-0000{i % 10:02d}.log").write_text("old\n")
    run_fake(tmp_path, monkeypatch, [fake_step("CPU suite (all)", PASSING_CTEST)])
    assert len(list(runs.glob("2*.log"))) == ta.KEEP_LOGS


def test_test_watch_still_follows_the_log(tmp_path, monkeypatch):
    steps = [
        fake_step("CPU suite (all)", FAILING_CTEST),
        fake_step("GPU suite (all)", PASSING_CTEST),
    ]
    _, _, path = run_fake(tmp_path, monkeypatch, steps)
    text, finished = tw.summary(path)
    assert finished
    assert "finished, exit 8" in text
    rows = [l.split() for l in text.splitlines() if l.startswith("  done")]
    # The plan's two steps, once each: the summary's "== ..." lines are not
    # read as more steps.
    assert [" ".join(r[1:4]) for r in rows] == ["CPU suite (all)", "GPU suite (all)"]
    assert "summary:" in text
    assert "     FAILED A.One (Failed)" in text


def test_test_watch_reads_a_run_in_progress(tmp_path):
    log = tmp_path / "run.log"
    log.write_text(
        "# test_affected.py --pr -- started 2026-12-04T10:00:00+01:00 on b\n"
        "== CPU suite (all): ctest\n== pytest (all): python\n\n== CPU suite (all)\n"
        " 12/1526 Test  #12: A.B ....   Passed    0.01 sec\n"
    )
    text, finished = tw.summary(log)
    assert not finished
    assert re.search(r"running\s+CPU suite \(all\)\s+12/1526", text)
    assert re.search(r"waiting\s+pytest \(all\)", text)


# ----------------------------------------------------------------- selection


def test_a_changed_script_runs_its_tests():
    picked, run_all = ta.python_selection(["scripts/test_affected.py"], False)
    assert picked == ["scripts/tests/test_test_affected.py"]
    assert not run_all
    picked, _ = ta.python_selection(["scripts/deploy.sh"], False)
    assert picked == []


def test_a_changed_test_watch_runs_the_tests_that_load_it():
    picked, run_all = ta.python_selection(["scripts/test_watch.py"], False)
    assert picked == ["scripts/tests/test_test_affected.py"]
    assert not run_all


def test_api_and_script_changes_select_both():
    picked, run_all = ta.python_selection(
        ["api/app/routers/site.py", "scripts/test_watch.py"], False
    )
    assert picked == [
        "api/tests/test_site_pages.py",
        "scripts/tests/test_test_affected.py",
    ]
    assert not run_all
    # Level 2: the whole pytest, whose testpaths hold the scripts' tests.
    _, run_all = ta.python_selection(["api/app/routers/site.py"], True)
    assert run_all


# --------------------------------------------------------------------- ninja
# Issue #439: two ninja versions on the server wiped each other's build log,
# and every build after rebuilt the whole library.


def fake_build(tmp_path, script: str) -> Path:
    """A build directory whose CMakeCache.txt names a fake ninja, and a
    different `ninja` first in PATH that must never run."""
    build = tmp_path / "build"
    build.mkdir(parents=True)
    program = tmp_path / "cache-bin" / "ninja"
    program.parent.mkdir()
    program.write_text("#!/bin/sh\n" + script)
    program.chmod(0o755)
    (build / "CMakeCache.txt").write_text(
        "CMAKE_GENERATOR:INTERNAL=Ninja\n" f"CMAKE_MAKE_PROGRAM:FILEPATH={program}\n"
    )
    return build


def path_ninja(tmp_path, monkeypatch) -> Path:
    other = tmp_path / "path-bin"
    other.mkdir()
    marker = tmp_path / "path-ninja-ran"
    (other / "ninja").write_text(f"#!/bin/sh\ntouch {marker}\nexit 1\n")
    (other / "ninja").chmod(0o755)
    monkeypatch.setenv("PATH", f"{other}:{__import__('os').environ['PATH']}")
    return marker


DEPS = """\
echo 'CMakeFiles/t.dir/tests/a.cpp.o: #deps 2, deps mtime 1 (VALID)'
echo '    /repo/tests/a.cpp'
echo '    /repo/include/a.hpp'
echo ''
"""


def test_ninja_comes_from_the_cmake_cache_not_from_path(tmp_path, monkeypatch):
    build = fake_build(tmp_path, DEPS)
    marker = path_ninja(tmp_path, monkeypatch)
    assert ta.make_program(build) == str(tmp_path / "cache-bin" / "ninja")
    deps = ta.ninja_deps(build, "CMakeFiles/t.dir/tests/a.cpp.o")
    assert deps == {"/repo/tests/a.cpp", "/repo/include/a.hpp"}
    assert not marker.exists()


def test_a_build_log_version_warning_is_an_error(tmp_path):
    build = fake_build(
        tmp_path,
        "echo 'ninja: warning: build log version is too new; starting over' >&2\n"
        + DEPS,
    )
    try:
        ta.ninja_deps(build, "x.o")
    except ta.NinjaError as e:
        assert "build log version is too new" in str(e)
        assert "#439" in str(e)
    else:
        raise AssertionError("the warning was ignored")


def test_a_cache_naming_a_missing_ninja_says_how_to_reconfigure(tmp_path):
    build = fake_build(tmp_path, DEPS)
    (tmp_path / "cache-bin" / "ninja").unlink()
    try:
        ta.make_program(build)
    except ta.NinjaError as e:
        assert "-DCMAKE_MAKE_PROGRAM=/usr/bin/ninja" in str(e)
    else:
        raise AssertionError("a missing ninja was accepted")


def test_the_build_plan_counts_steps_and_gives_the_first_reasons(tmp_path):
    build = fake_build(
        tmp_path,
        """\
echo 'ninja explain: command line not found in log for src/a.cpp.o' >&2
echo 'ninja explain: src/a.cpp.o is dirty' >&2
echo 'ninja explain: output src/b.cpp.o older than most recent input include/b.hpp (1 vs 2)' >&2
echo '[1/3] Building CXX object src/a.cpp.o'
echo '[2/3] Building CXX object src/b.cpp.o'
echo '[3/3] Linking CXX executable t'
""",
    )
    plan = ta.build_plan(build, ["t"])
    assert plan == [
        "ninja plans 3 step(s)",
        "  command line not found in log for src/a.cpp.o",
        "  output src/b.cpp.o older than most recent input include/b.hpp (1 vs 2)",
    ]
    assert ta.build_plan(fake_build(tmp_path / "up", ""), ["t"]) == [
        "ninja plans 0 step(s)"
    ]


# ------------------------------------------------------------ the registry
# Issue #546: a test that prices through default_registry() reaches adapters
# and engines whose headers it never includes.


def fake_library(tmp_path, monkeypatch) -> Path:
    """A repository and its build: registry.cpp includes the quanto
    adapter's header, the adapter the tree engine's; the xVA code is
    outside the registry. testQuanto includes registry.hpp only."""
    repo = tmp_path / "repo"
    inc = "include/quantModeling"
    deps = {
        "quantModeling.dir/src/pricers/registry.cpp.o": [
            "src/pricers/registry.cpp",
            f"{inc}/pricers/registry.hpp",
            f"{inc}/pricers/adapters/quanto.hpp",
        ],
        "quantModeling.dir/src/pricers/adapters/quanto.cpp.o": [
            "src/pricers/adapters/quanto.cpp",
            f"{inc}/pricers/adapters/quanto.hpp",
            f"{inc}/engines/tree.hpp",
        ],
        "quantModeling.dir/src/engines/tree.cpp.o": [
            "src/engines/tree.cpp",
            f"{inc}/engines/tree.hpp",
        ],
        "quantModeling.dir/src/risk/xva.cpp.o": [
            "src/risk/xva.cpp",
            f"{inc}/risk/xva.hpp",
        ],
        "quantModeling_tests.dir/tests/testQuanto.cpp.o": [
            "tests/testQuanto.cpp",
            f"{inc}/pricers/registry.hpp",
        ],
        "quantModeling_tests.dir/tests/testXva.cpp.o": [
            "tests/testXva.cpp",
            f"{inc}/risk/xva.hpp",
        ],
    }
    cases = []
    for obj, files in deps.items():
        target = f"CMakeFiles/{obj}"
        lines = [f"{target}: #deps {len(files)}, deps mtime 1 (VALID)"]
        lines += [f"    {repo / f}" for f in files] + [""]
        echo = "\n".join(f"echo '{l}'" for l in lines)
        cases.append(f"{target}) {echo} ;;")
    build = fake_build(
        tmp_path,
        'shift 4\nfor t in "$@"; do case "$t" in\n'
        + "\n".join(cases)
        + "\nesac; done\n",
    )
    for obj, files in deps.items():
        o = build / "CMakeFiles" / obj
        o.parent.mkdir(parents=True, exist_ok=True)
        o.touch()
        for f in files:
            (repo / f).parent.mkdir(parents=True, exist_ok=True)
            (repo / f).touch()
    (repo / "CMakeLists.txt").touch()
    monkeypatch.setattr(ta, "ROOT", repo)
    return build


def test_an_engine_the_registry_reaches_selects_the_registry_tests(
    tmp_path, monkeypatch
):
    build = fake_library(tmp_path, monkeypatch)
    assert ta.registry_reach(build) == {
        "src/pricers/registry.cpp",
        "src/pricers/adapters/quanto.cpp",
        "src/engines/tree.cpp",
    }
    for changed in ("src/engines/tree.cpp", "src/pricers/adapters/quanto.cpp"):
        picked = ta.affected_tests(build, "quantModeling_tests.dir", [changed])
        assert picked == (["tests/testQuanto.cpp"], False)


def test_code_outside_the_registry_selects_as_before(tmp_path, monkeypatch):
    build = fake_library(tmp_path, monkeypatch)
    picked = ta.affected_tests(build, "quantModeling_tests.dir", ["src/risk/xva.cpp"])
    assert picked == (["tests/testXva.cpp"], False)


def test_a_new_adapter_without_an_object_selects_the_registry_tests(
    tmp_path, monkeypatch
):
    build = fake_library(tmp_path, monkeypatch)
    picked = ta.affected_tests(
        build, "quantModeling_tests.dir", ["src/pricers/adapters/new.cpp"]
    )
    assert picked == (["tests/testQuanto.cpp"], False)


# ------------------------------------------------------- kernel cache (#620)


def test_the_kernel_cache_is_pruned_and_a_cold_one_announced(tmp_path):
    tool = tmp_path / "qm_kernel_cache"
    tool.write_text(
        "#!/bin/sh\n"
        'echo "args $*"\n'
        'echo "kernel cache: cold -- every GPU test that prices a script compiles it again"\n'
    )
    tool.chmod(0o755)
    out = io.StringIO()
    ta.prune_kernel_cache(tmp_path, ta.Console(None, False, out))
    assert out.getvalue().splitlines() == [
        "GPU: args prune 7",
        "GPU: kernel cache: cold -- every GPU test that prices a script compiles it again",
    ]


def test_without_the_cache_tool_nothing_is_pruned(tmp_path):
    out = io.StringIO()
    ta.prune_kernel_cache(tmp_path, ta.Console(None, False, out))
    assert out.getvalue() == ""


def test_prettier_names_the_unformatted_files():
    lines = [
        "Checking formatting...",
        "[warn] src/features/pricing/scripting/CompileSummary.tsx",
        "[warn] src/shared/ui/compute-breakdown.test.tsx",
        "[warn] Code style issues found in 2 files. Run Prettier with --write to fix.",
    ]
    out = ta.parse_prettier(lines, 1)
    assert out.counts.startswith("2 file(s) not formatted")
    assert any("CompileSummary.tsx" in l for f in out.failures for l in f.output)
    assert (
        ta.parse_prettier(["All matched files use Prettier code style!"], 0).counts
        == "ok"
    )


def test_a_validation_file_picks_its_own_test():
    for path in (
        "validation/autocall_slv/document.md",
        "docs/validation/autocall-slv.md",
    ):
        assert ta.python_selection([path], level2=False) == (
            ["api/tests/test_validation_files.py"],
            False,
        )
