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
from app.routers import backtest as backtest_router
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


def test_a_full_queue_is_refused_at_once(slots, monkeypatch):
    """A waiting computation holds a thread of the pool every route shares:
    past QM_PRICING_QUEUE of them the next is refused without waiting."""
    slots(n=1, wait=5.0)
    monkeypatch.setattr(compute_slots, "waiting", threading.BoundedSemaphore(2))
    release = threading.Event()

    async def many():
        computing = asyncio.ensure_future(compute_slots.run(release.wait, 5.0))
        await asyncio.sleep(0.05)
        kept = [asyncio.ensure_future(compute_slots.run(lambda: 1)) for _ in range(2)]
        await asyncio.sleep(0.1)
        asked = time.perf_counter()
        with pytest.raises(HTTPException) as refused:
            await compute_slots.run(lambda: 1)
        assert time.perf_counter() - asked < 1.0
        release.set()
        assert await computing is True
        assert await asyncio.gather(*kept) == [1, 1]
        # the queue is empty again
        assert await compute_slots.run(lambda: 2) == 2
        return refused.value.status_code

    assert asyncio.run(many()) == 429


def _share(computing, waiting):
    return compute_slots.Share(
        threading.BoundedSemaphore(computing), threading.BoundedSemaphore(waiting)
    )


def test_a_burst_of_short_computations_passes(slots, monkeypatch):
    slots(n=3, wait=20.0)
    monkeypatch.setattr(compute_slots, "waiting", threading.BoundedSemaphore(4))
    monkeypatch.setattr(compute_slots, "QUEUE_GRACE_S", 10.0)  # a loaded machine

    async def many():
        return await asyncio.gather(
            *(compute_slots.run(time.sleep, 0.005) for _ in range(40))
        )

    assert asyncio.run(many()) == [None] * 40


def test_waiting_backtests_do_not_fill_the_queue_of_the_prices(slots, monkeypatch):
    slots(n=2, wait=30.0, timeout=30.0)
    monkeypatch.setattr(compute_slots, "waiting", threading.BoundedSemaphore(3))
    monkeypatch.setattr(compute_slots, "backtests", _share(1, 1))
    release = threading.Event()

    def held(started):
        started.set()
        return release.wait(30.0)

    async def until(condition):
        async with asyncio.timeout(20):
            while not condition():
                await asyncio.sleep(0.01)

    async def many():
        computing, priced = threading.Event(), threading.Event()
        tests = [
            asyncio.ensure_future(backtest_router._guarded(held, computing))
            for _ in range(6)
        ]
        # one computes, one waits, the others are refused
        await until(lambda: sum(t.done() for t in tests) == 4)
        await until(computing.is_set)
        # a slot is free, and a price takes it
        price = asyncio.ensure_future(compute_slots.run(held, priced))
        await until(priced.is_set)
        # every slot is taken: the next price still finds a place to wait
        waits = asyncio.ensure_future(compute_slots.run(lambda: 2, what="pricing"))
        await until(lambda: compute_slots.waiting._value == 1)
        assert not waits.done()
        release.set()
        assert await waits == 2 and await price is True
        return await asyncio.gather(*tests, return_exceptions=True)

    done = asyncio.run(many())
    assert done.count(True) == 2
    assert [e.status_code for e in done if e is not True] == [429] * 4


def test_a_backtest_given_up_on_still_leaves_its_audit_event(slots, monkeypatch):
    slots(n=2, timeout=0.2)
    release, sent = threading.Event(), threading.Event()
    events = []

    def emit(kind, payload):
        events.append((kind, payload))
        sent.set()

    monkeypatch.setattr(backtest_router, "emit", emit)
    monkeypatch.setattr(backtest_router.record, "payload", lambda *a: a)

    def run_strategy(req):
        release.wait(5.0)
        return "recorded"

    async def run():
        with pytest.raises(HTTPException) as late:
            await backtest_router._guarded(
                backtest_router._audited, "strategy", run_strategy, "req"
            )
        assert events == []
        release.set()
        return late.value.status_code

    assert asyncio.run(run()) == 408
    assert sent.wait(5.0)
    [(kind, payload)] = events
    assert kind == backtest_router.record.EVENT_TYPE
    assert payload == ("strategy", "req", "recorded")


def test_backtests_leave_a_slot_to_the_other_computations(slots, monkeypatch):
    sem = slots(n=2, wait=0.2)
    monkeypatch.setattr(compute_slots, "backtests", _share(1, 1))
    release = threading.Event()

    async def both():
        first = asyncio.ensure_future(backtest_router._guarded(release.wait, 5.0))
        await asyncio.sleep(0.05)
        with pytest.raises(HTTPException) as busy:
            await backtest_router._guarded(lambda: 1)
        assert await compute_slots.run(lambda: 2) == 2
        # a read of the database waits for no slot
        assert await backtest_router._guarded(lambda: 3, computes=False) == 3
        release.set()
        assert await first is True
        assert await backtest_router._guarded(lambda: 4) == 4
        return busy.value.status_code

    assert asyncio.run(both()) == 429
    # every slot was given back, the refused one's too
    assert [sem.acquire(blocking=False) for _ in range(3)] == [True, True, False]


def test_a_backtest_past_its_timeout_gets_408(slots):
    slots(n=2, timeout=0.2)
    release = threading.Event()

    async def run():
        with pytest.raises(HTTPException) as late:
            await backtest_router._guarded(release.wait, 5.0)
        release.set()
        return late.value

    late = asyncio.run(run())
    assert late.status_code == 408 and "The backtest timed out" in late.detail


def _on_the_loop() -> bool:
    try:
        asyncio.get_running_loop()
    except RuntimeError:
        return False
    return True


def test_a_portfolio_is_migrated_off_the_event_loop(monkeypatch):
    """Migrating reads closes in the database: on the loop, every other
    request would wait for it."""
    seen = []

    def migrate(pf):
        seen.append(_on_the_loop())
        return pf

    monkeypatch.setattr(pv_router, "migrate", migrate)
    pf = Portfolio(id="p", version=2, base_currency="USD")
    asyncio.run(pv_router.portfolio_migrate(pv_router.MigrateRequest(portfolio=pf)))
    asyncio.run(pv_router._checked(pf))
    assert seen == [False, False]


def test_a_portfolio_too_large_is_refused_before_it_is_migrated(monkeypatch):
    monkeypatch.setattr(pv_router, "migrate", lambda pf: pytest.fail("migrated"))
    monkeypatch.setattr(pv_router, "MAX_INSTRUMENTS", 1)
    many = [Instrument(id=f"EQ:{t}", label=t, spec=EquitySpec(ticker=t)) for t in "AB"]
    pf = Portfolio(id="p", version=1, base_currency="USD", instruments=many)
    with pytest.raises(HTTPException) as refused:
        asyncio.run(pv_router.portfolio_migrate(pv_router.MigrateRequest(portfolio=pf)))
    assert refused.value.status_code == 422
