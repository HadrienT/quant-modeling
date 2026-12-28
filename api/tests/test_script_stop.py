"""A script's simulation whose route has given up is stopped inside the C++
(issue #981): it frees its slot in a fraction of a second instead of running
to its end, and a run that is not stopped keeps its numbers."""

import asyncio
import threading
import time
from datetime import date
from types import SimpleNamespace

import pytest
import quantmodeling as qm
from fastapi import HTTPException

from app import cancellation, compute_slots, portfolio_scripts

ASIAN = """2025-09-01 2025-12-01 2026-03-02
    a = a + spot()
2026-06-01
    a = a + spot()
    pays max(a / 4 - 100, 0)
"""
DIGITAL = """2026-06-01
    if spot() > 100 then
        pays 1
    endIf
"""
BERMUDAN = """2025-12-01 2026-03-02 2026-06-01
    if exercise() then
        pays max(100 - spot(), 0)
    endIf
"""
HESTON = dict(v0=0.04, kappa=2.0, theta=0.04, xi=0.3, rho=-0.6)
#: Every way price_script simulates on the CPU.
RUNS = {
    "plain": (ASIAN, {}),
    "one thread": (ASIAN, dict(threads=1)),
    "pcg32": (ASIAN, dict(sampler="pseudo")),
    "fuzzy": (DIGITAL, dict(fuzzy=True)),
    "heston": (ASIAN, dict(model="heston", heston=HESTON)),
    "bias": (ASIAN, dict(model="heston", heston=HESTON, bias_estimate=True)),
    "exercise": (BERMUDAN, {}),
    "adjoint": (ASIAN, dict(greeks_method="aad")),
    "adjoint, exercise": (BERMUDAN, dict(greeks_method="aad")),
    "vibrato": (DIGITAL, dict(greeks_method="aad", second_order=True)),
}


def _price(name, n_paths, **kw):
    script, options = RUNS[name]
    return qm.price_script(
        script,
        100.0,
        0.03,
        0.01,
        0.2,
        "2025-06-02",
        n_paths=n_paths,
        device="cpu",
        **{**options, **kw},
    )


@pytest.mark.parametrize("name", RUNS)
def test_a_run_stops_soon_after_it_is_told(name):
    asked = time.perf_counter() + 0.3
    with pytest.raises(qm.SimulationStopped):
        # hours on this path count
        _price(name, 2_000_000_000, cancel=lambda: time.perf_counter() > asked)
    assert time.perf_counter() - asked < 5.0


@pytest.mark.parametrize("name", RUNS)
def test_a_run_that_is_not_stopped_keeps_its_numbers(name):
    alone, watched = (
        _price(name, 4096, **kw) for kw in ({}, dict(cancel=lambda: False))
    )
    assert alone["npv"] == watched["npv"]
    assert alone["mc_std_error"] == watched["mc_std_error"]
    assert alone["greeks"] == watched["greeks"]


def test_a_failing_stop_test_is_raised_not_swallowed():
    def broken():
        raise KeyError("broken")

    with pytest.raises(KeyError, match="broken"):
        _price("plain", 100_000, cancel=broken)


def test_a_stop_is_no_refusal():
    assert not issubclass(qm.SimulationStopped, (RuntimeError, ValueError))


def test_an_abandoned_simulation_gives_its_slot_back(monkeypatch):
    slots = threading.BoundedSemaphore(1)
    monkeypatch.setattr(compute_slots, "slots", slots)

    def pricing():
        script, _ = RUNS["plain"]
        return cancellation.stoppable(
            qm.price_script,
            script,
            100.0,
            0.03,
            0.01,
            0.2,
            "2025-06-02",
            n_paths=2_000_000_000,
        )

    async def ask():
        with pytest.raises(HTTPException) as timed_out:
            await compute_slots.run(pricing, timeout_s=0.3, what="pricing")
        assert await asyncio.to_thread(slots.acquire, True, 5.0)
        slots.release()
        return timed_out.value

    assert asyncio.run(ask()).status_code == 408


def test_an_abandoned_mark_is_not_a_failed_one(monkeypatch):
    """A past date's mark is stored (MarkStore): one cut by the route's
    timeout must not be kept as "pricing failed"."""

    def stopped(*args):
        raise cancellation.Cancelled("abandoned")

    monkeypatch.setattr(portfolio_scripts, "_mark_equity", stopped)
    spec = SimpleNamespace(expiry=date(2027, 1, 4), curve=None, currency="USD")
    with pytest.raises(cancellation.Cancelled):
        portfolio_scripts.mark(spec, date(2026, 6, 1), None)


def test_scripts_are_checked_one_at_a_time(monkeypatch):
    """The longest script the parser takes holds about 0.5 GB: several checks
    at once would fill the container."""
    monkeypatch.setattr(compute_slots, "parses", threading.BoundedSemaphore(1))
    running, most = [], []

    def parse():
        running.append(1)
        most.append(len(running))
        time.sleep(0.05)
        running.pop()

    async def both():
        await asyncio.gather(
            *(compute_slots.run(parse, slot=False, what="pricing") for _ in range(3))
        )

    asyncio.run(both())
    assert most == [1, 1, 1]


def test_a_queue_of_checks_does_not_fill_the_thread_pool(monkeypatch):
    """Every route shares that pool: past the queue a check is refused at
    once, its thread given back."""
    monkeypatch.setattr(compute_slots, "parses", threading.BoundedSemaphore(1))
    monkeypatch.setattr(compute_slots, "parse_queue", threading.BoundedSemaphore(2))
    release = threading.Event()

    def check():
        return compute_slots.run(release.wait, 5.0, slot=False, what="pricing")

    async def many():
        kept = [asyncio.ensure_future(check()) for _ in range(2)]
        await asyncio.sleep(0.1)
        asked = time.perf_counter()
        with pytest.raises(HTTPException) as refused:
            await check()
        assert time.perf_counter() - asked < 1.0
        release.set()
        assert await asyncio.gather(*kept) == [True, True]
        return refused.value

    refused = asyncio.run(many())
    assert refused.status_code == 429 and "being checked" in refused.detail
