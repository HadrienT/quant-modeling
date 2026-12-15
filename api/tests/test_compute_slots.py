"""The other heavy routes share the pricing slots (issue #358): the xVA,
simulation, local-vol calibration and portfolio valuation routes wait for
one of the QM_PRICING_SLOTS slots the pricings use (429 when none frees up),
answer 408 past their timeout and stop at their next check, and mark their
computation GPU-busy so that the idle trim of the GPU pools waits for it."""

import asyncio
import threading
import time
from datetime import date

import pytest
from fastapi import HTTPException

from app import cancellation, compute_slots, gpu_pool
from app import portfolio_valuation as pv
from app.portfolio_schemas import EquitySpec, Instrument, Portfolio, Trade
from app.routers import pricing, simulation
from app.routers import portfolio_valuation as pv_router
from app.routers import xva as xva_router
from app.schemas import BSPathRequest, SimulationPathsResponse

BS = BSPathRequest(spot=100.0, vol=0.2, ttm=1.0)


@pytest.fixture
def slots(monkeypatch):
    def set_up(n=1, wait=0.2, timeout=5.0):
        monkeypatch.setattr(compute_slots, "slots", threading.BoundedSemaphore(n))
        monkeypatch.setattr(compute_slots, "SLOTS", n)
        monkeypatch.setattr(compute_slots, "SLOT_WAIT_S", wait)
        monkeypatch.setattr(compute_slots, "LONG_TIMEOUT_S", timeout)
        monkeypatch.setattr(compute_slots, "PRICING_TIMEOUT_S", timeout)
        return compute_slots.slots

    return set_up


def _paths(req):
    return SimulationPathsResponse(model="black_scholes", time_grid=[0.0], paths=[])


def test_a_simulation_waits_for_the_slot_a_pricing_holds_then_gets_429(
    slots, monkeypatch
):
    slots(n=1, wait=0.2)
    monkeypatch.setattr(simulation, "_simulate_black_scholes", _paths)
    release = threading.Event()

    async def both():
        pricing_ = asyncio.ensure_future(pricing._run_with_timeout(release.wait, 5.0))
        await asyncio.sleep(0.05)
        with pytest.raises(HTTPException) as busy:
            await simulation.simulate_black_scholes(BS)
        release.set()
        await pricing_
        # the slot is free again: the same request now computes
        return busy.value, await simulation.simulate_black_scholes(BS)

    busy, ok = asyncio.run(both())
    assert busy.status_code == 429 and "every computing slot (1)" in busy.detail
    assert ok.model == "black_scholes"


def test_an_xva_past_its_timeout_gets_408_and_stops_at_its_next_check(
    slots, monkeypatch
):
    sem = slots(n=1, wait=0.2, timeout=0.3)
    steps, done = [], threading.Event()

    def long_xva(_req):
        try:
            for i in range(100):  # 5 s if nothing stopped it
                cancellation.check()
                steps.append(i)
                time.sleep(0.05)
        finally:
            done.set()

    started = time.perf_counter()
    with pytest.raises(HTTPException) as timed_out:
        asyncio.run(xva_router._computed(long_xva, None))
    assert timed_out.value.status_code == 408
    assert "The xVA timed out after 0.3 seconds" in timed_out.value.detail
    assert time.perf_counter() - started < 1.0
    # it stopped at a check, and kept its slot until then
    assert done.wait(2.0)
    assert len(steps) < 15
    assert sem.acquire(blocking=False)
    sem.release()


def test_a_simulation_is_marked_gpu_busy_while_it_runs(slots, monkeypatch):
    slots(n=1)
    seen = []

    def probe(req):
        seen.append(gpu_pool._running)
        return _paths(req)

    monkeypatch.setattr(simulation, "_simulate_black_scholes", probe)
    before = gpu_pool._running
    asyncio.run(simulation.simulate_black_scholes(BS))
    assert seen == [before + 1]
    assert gpu_pool._running == before


def test_a_portfolio_history_stops_between_its_days(monkeypatch):
    """The history walks the days one by one: once its route has answered
    408, the next day is not valued."""
    monkeypatch.setattr(pv, "prefetch_marks", lambda *a: None)
    monkeypatch.setattr(pv, "snapshot", lambda *a, **k: None)
    monkeypatch.setattr(pv, "MarketData", lambda since: None)
    monkeypatch.setattr(pv, "_ccy", lambda inst, md: "USD")
    monkeypatch.setattr(pv, "_flows_base", lambda *a: 0.0)
    flag = threading.Event()
    valued = []

    def value(pf, d, md, by_id):
        valued.append(d)
        if len(valued) == 3:
            flag.set()  # the route gave up while this day was valued
        return 0.0

    monkeypatch.setattr(pv, "_portfolio_value", value)
    pf = Portfolio(
        id="p",
        version=2,
        base_currency="USD",
        instruments=[Instrument(id="EQ:A", label="A", spec=EquitySpec(ticker="A"))],
        transactions=[
            Trade(
                id="1",
                instrument_id="EQ:A",
                trade_date=date(2026, 6, 1),
                quantity=1,
                price=1.0,
            )
        ],
    )
    with pytest.raises(cancellation.Cancelled):
        cancellation.run_with(flag, pv.history, pf, date(2026, 6, 1), date(2026, 9, 1))
    assert len(valued) == 3  # the previous close and two days, then it stopped


def test_the_portfolio_routes_compute_in_the_slots(slots, monkeypatch):
    slots(n=1, wait=0.1)
    monkeypatch.setattr(pv_router.pv, "snapshot", lambda *a: pytest.fail("ran"))
    release = threading.Event()
    req = pv_router.SnapshotRequest(
        portfolio=Portfolio(id="p", version=2, base_currency="USD")
    )

    async def both():
        held = asyncio.ensure_future(compute_slots.run(release.wait, 5.0))
        await asyncio.sleep(0.05)
        with pytest.raises(HTTPException) as busy:
            await pv_router.portfolio_snapshot(req)
        release.set()
        await held
        return busy.value.status_code

    assert asyncio.run(both()) == 429
