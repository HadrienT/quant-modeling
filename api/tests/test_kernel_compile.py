"""What a pricing says of its script's GPU kernels, and the Scripting page's
Compile (issue 626): the compile time is its own phase, taken out of the
engine's; a compile request reports each kernel once, and says why there is
nothing to compile when there is not. The GPU side is tested in
tests/gpu/testGpuScriptJit.cpp (the CI has no GPU)."""

import os
from contextlib import contextmanager
from dataclasses import replace

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import pytest  # noqa: E402
from fastapi.testclient import TestClient  # noqa: E402

from api.app import kernel_compile as kc  # noqa: E402
from api.app import valuation  # noqa: E402
from api.app.main import app  # noqa: E402
from api.app.routers import pricing as router  # noqa: E402
from api.app.schemas import ComputeDevice, ScriptRequest  # noqa: E402

client = TestClient(app)

SCRIPT = "2027-06-01\n    pays max(spot() - 100, 0)\n"


def entry(kind, outcome, ms=0.0, why=""):
    return {"kind": kind, "outcome": outcome, "ms": ms, "why": why}


def priced(kernels, engine_s=5.0, other_s=0.1):
    return valuation.Priced(
        response=None,
        duration_s=engine_s + other_s,
        phases={"market": 0.0, "calibration": 0.0, "engine": engine_s},
        kernels=kernels,
    )


def test_a_compile_is_its_own_phase_taken_out_of_the_engine():
    p = priced(
        [entry("price", "compiled", 3000.0), entry("adjoint", "compiled", 1200.0)]
    )
    t = router._timings(p)
    assert t.compile_ms == pytest.approx(4200.0)
    assert t.engine_ms == pytest.approx(800.0)
    total = t.market_ms + t.calibration_ms + t.engine_ms + t.compile_ms + t.other_ms
    assert total == pytest.approx(p.duration_s * 1000)


def test_the_report_counts_each_outcome_and_only_what_was_asked():
    r = router._kernels(
        [
            entry("price", "compiled", 2500.0),
            entry("price", "in_memory"),
            entry("adjoint", "read_from_cache", 3.0),
            entry("tangent", "interpreted", why="serial units"),
        ]
    )
    assert (r.compiled, r.read_from_cache, r.in_memory) == (1, 1, 1)
    assert r.compile_ms == pytest.approx(2500.0)
    # a run that took the interpreter, or none on the GPU: no report
    assert router._kernels([entry("price", "interpreted", why="x")]) is None
    assert router._kernels([]) is None


def test_a_kernel_asked_again_is_listed_once():
    kernels = kc.kernels_asked(
        [
            entry("price", "compiled", 2000.0),
            entry("price", "in_memory"),  # the same run asked again
            entry("adjoint", "read_from_cache", 2.0),
            entry("price", "compiled", 1500.0),  # a coarse level: its own source
        ]
    )
    assert [(k.kind, k.outcome) for k in kernels] == [
        ("price", "compiled"),
        ("adjoint", "read_from_cache"),
        ("price", "compiled"),
    ]


@pytest.fixture
def gpu_server(monkeypatch):
    """A server with a GPU whose script pricing logs `log` (no CUDA here)."""
    log: list[dict] = []
    asked: list[ScriptRequest] = []

    @contextmanager
    def fake_log(compile_only=False):
        assert compile_only
        entries: list[dict] = []
        yield entries
        entries.extend(log)

    def price(req):
        asked.append(req)

    monkeypatch.setattr(kc, "_has_gpu", lambda: True)
    monkeypatch.setattr(kc, "kernel_log", fake_log)
    monkeypatch.setitem(
        valuation.PRODUCTS, "script", replace(valuation.PRODUCTS["script"], price=price)
    )
    return log, asked


def test_compile_runs_prices_route_on_few_paths_without_a_target(gpu_server):
    log, asked = gpu_server
    log += [entry("price", "compiled", 2100.0), entry("adjoint", "compiled", 900.0)]
    req = ScriptRequest(
        script=SCRIPT,
        spot=100.0,
        vol=0.2,
        n_paths=500_000,
        device=ComputeDevice.gpu,
        greeks_method="aad",
    )
    out = kc.compile_script(req)
    assert out.gpu and out.note is None
    assert [k.kind for k in out.kernels] == ["price", "adjoint"]
    assert out.compile_ms == pytest.approx(3000.0)
    (stand_in,) = asked
    assert stand_in.n_paths == kc.STAND_IN_PATHS
    assert stand_in.precision is None
    assert stand_in.device == ComputeDevice.auto  # 'gpu' would refuse the CPU stand-in
    assert stand_in.greeks_method == "aad" and stand_in.script == SCRIPT


def test_compile_says_why_there_is_nothing_to_compile(gpu_server, monkeypatch):
    log, _ = gpu_server
    req = ScriptRequest(script=SCRIPT, spot=100.0, vol=0.2)
    assert "on the CPU" in kc.compile_script(req).note  # the server chose the CPU
    log.append(entry("price", "interpreted", why="serial units"))
    assert "interpreted" in kc.compile_script(req).note
    log[:] = [entry("price", "read_from_cache", 2.0)]
    assert "already compiled" in kc.compile_script(req).note
    cpu = req.model_copy(update={"device": ComputeDevice.cpu})
    assert "CPU" in kc.compile_script(cpu).note
    monkeypatch.setattr(kc, "_has_gpu", lambda: False)
    no_gpu = kc.compile_script(req)
    assert not no_gpu.gpu and "no GPU" in no_gpu.note


def test_the_compile_route_answers_on_a_server_without_a_gpu(monkeypatch):
    # The CI's module is a CPU-only build, the server's is built with CUDA
    # (#677): the no-GPU answer is checked through the route on both.
    monkeypatch.setattr(kc, "_has_gpu", lambda: False)
    body = client.post(
        "/price/scripted/compile",
        json={"script": SCRIPT, "spot": 100.0, "vol": 0.2, "rate": 0.03},
    ).json()
    assert body["gpu"] is False and body["kernels"] == []
    assert "no GPU" in body["note"]
