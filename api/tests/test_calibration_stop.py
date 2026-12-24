"""A calibration whose route has given up is stopped inside the C++ (issue
#846): it frees its slot, is named in the 408, and leaves nothing in the
cache. A refusal that depends on the surface alone is kept there instead."""

import asyncio
import os
import subprocess
import sys
import threading
import time

import pytest
import quantmodeling as qm
from fastapi import HTTPException

from app import cancellation, compute_slots, heston_hull_white, rough_vol
from app import stochastic_vol as sv
from app.keyed_cache import KeyedCache
from test_rough_vol import _market as rough_market
from test_stochastic_vol import _fit, _market

HW = (0.05, 0.01, 0.2, 0.0)


class CountingFlag(cancellation.Flag):
    """Says stop at its `at`-th reading (never when None)."""

    def __init__(self, at=None):
        super().__init__()
        self.at, self.readings = at, 0
        self._count = threading.Lock()

    def is_set(self):
        with self._count:
            self.readings += 1
            return self.at is not None and self.readings >= self.at


@pytest.fixture(autouse=True)
def _empty_caches():
    heston_hull_white._cache.clear()
    rough_vol._cache.clear()
    yield
    heston_hull_white._cache.clear()
    rough_vol._cache.clear()


def _smile():
    strikes, ttms, vols = [], [], []
    for t in (0.5, 1.0):
        for k in (80.0, 90.0, 100.0, 110.0, 120.0):
            strikes.append(k)
            ttms.append(t)
            vols.append(0.22 - 0.001 * (k - 100.0))
    return strikes, ttms, vols


def _slice_quotes():
    quotes = []
    for strike, vol in ((80.0, 0.25), (90.0, 0.22), (100.0, 0.2), (110.0, 0.19)):
        q = qm.SABRSliceQuote()
        q.strike, q.market_iv, q.weight = strike, vol, 1.0
        quotes.append(q)
    return quotes


def _curve():
    return [0.5, 1.0, 5.0, 20.0], [0.985, 0.97, 0.86, 0.55]


NATIVE = {
    "heston": lambda **kw: cancellation.stoppable(
        qm.calibrate_heston, *_smile(), 100.0, 0.03, 0.01, **kw
    ),
    "heston_hull_white": lambda **kw: cancellation.stoppable(
        qm.calibrate_heston,
        *_smile(),
        100.0,
        0.03,
        0.01,
        hull_white=dict(mean_reversion=0.05, sigma=0.01, rho=0.2, rho_variance=0.0),
        **kw,
    ),
    "sabr": lambda **kw: cancellation.stoppable(
        qm.calibrate_sabr_slice,
        quotes=_slice_quotes(),
        forward=100.0,
        ttm=0.5,
        beta=0.5,
        **kw,
    ),
    "hull_white": lambda **kw: cancellation.stoppable(
        qm.calibrate_hull_white,
        *_curve(),
        *_curve(),
        [(1.0, 5.0, 0.01), (2.0, 5.0, 0.0098), (5.0, 5.0, 0.009), (5.0, 10.0, 0.0085)],
        **kw,
    ),
    "rough_bergomi": lambda **kw: cancellation.stoppable(
        qm.calibrate_rough_bergomi,
        [(t, k, 0.2 - 0.3 * k) for t in (0.1, 0.25) for k in (-0.1, 0.0, 0.05)],
        [0.1, 0.25],
        [0.004, 0.0105],
        n_paths=500,
        steps_per_year=80,
        **kw,
    ),
}


def _numbers(fit):
    return {k: v for k, v in fit.items() if "seconds" not in k and "time" not in k}


@pytest.mark.parametrize("name", NATIVE)
def test_every_native_calibration_reads_the_flag(name):
    fit = NATIVE[name]
    alone = fit()
    never = CountingFlag()
    assert _numbers(cancellation.run_with(never, fit)) == _numbers(alone)
    assert never.readings > 3
    stops = CountingFlag(at=3)
    with pytest.raises(cancellation.Cancelled):
        cancellation.run_with(stops, fit)
    assert stops.readings < never.readings


_READINGS = """
import itertools, os, sys
os.sched_setaffinity(0, sorted(os.sched_getaffinity(0))[: int(sys.argv[1])])
import quantmodeling as qm

n = itertools.count()
strikes, ttms = [80.0, 90.0, 100.0, 110.0, 120.0] * 2, [0.5] * 5 + [1.0] * 5
qm.calibrate_heston(
    strikes, ttms, [0.22 - 0.001 * (k - 100.0) for k in strikes], 100.0, 0.03, 0.01,
    hull_white=dict(mean_reversion=0.05, sigma=0.01, rho=0.2, rho_variance=0.0),
    cancel=lambda: next(n) < 0,
)
print(next(n))
"""


def test_the_flag_is_read_between_the_exact_surfaces_of_a_slope():
    """On a hard surface most of a Heston-Hull-White fit goes into the six
    exact surfaces of the slope of its gap, priced one per CPU at a time. One
    CPU makes six batches of them and two make three, each with its reading;
    nothing else in the fit depends on the CPUs."""
    if len(os.sched_getaffinity(0)) < 2:
        pytest.skip("needs two CPUs")
    one, two = (
        int(subprocess.check_output([sys.executable, "-c", _READINGS, cpus]))
        for cpus in "12"
    )
    assert one - two == 3


def test_a_failing_stop_test_is_raised_not_swallowed():
    def broken():
        raise KeyError("broken")

    with pytest.raises(KeyError, match="broken"):
        qm.calibrate_heston(*_smile(), 100.0, 0.03, 0.01, cancel=broken)


def test_a_stop_is_no_refusal():
    """The callers turn RuntimeError and ValueError into "this surface cannot
    be fitted": a stop must go through them."""
    assert not issubclass(qm.CalibrationStopped, (RuntimeError, ValueError))
    assert not issubclass(cancellation.Cancelled, (RuntimeError, ValueError))
    assert issubclass(qm.InvalidInput, RuntimeError)  # what callers caught before


def _until_stopped(started=None):
    """A native fit that only ends when it is told to stop."""

    def fit(*args, cancel=None, **kwargs):
        if started is not None:
            started.append(1)
        for _ in range(200):  # 10 s
            if cancel is not None and cancel():
                raise qm.CalibrationStopped("stopped")
            time.sleep(0.05)
        raise AssertionError("never told to stop")

    return fit


CALIBRATIONS = {
    "heston": (
        "calibrate_heston",
        lambda: sv.calibrate(_market()),
        "Heston and its local-vol leverage to the TEST surface",
        lambda: sv._cache,
    ),
    "heston_hull_white": (
        "calibrate_heston",
        lambda: heston_hull_white.calibrate(_market(), *HW),
        "Heston under Hull-White rates to the TEST surface",
        lambda: heston_hull_white._cache,
    ),
    "rough_bergomi": (
        "calibrate_rough_bergomi",
        lambda: rough_vol.calibrate(rough_market()),
        "rough Bergomi to the TEST surface",
        lambda: rough_vol._cache,
    ),
}
#: Rough Bergomi's fit is not stopped: it would never end (rough_vol.py).
STOPPED = ["heston", "heston_hull_white"]


@pytest.mark.parametrize("name", STOPPED)
def test_a_timed_out_calibration_is_named_stopped_and_not_cached(name, monkeypatch):
    native, calibrate, label, cache = CALIBRATIONS[name]
    slots = threading.BoundedSemaphore(1)
    monkeypatch.setattr(compute_slots, "slots", slots)
    started = []
    monkeypatch.setattr(qm, native, _until_stopped(started))

    async def ask():
        with pytest.raises(HTTPException) as timed_out:
            await compute_slots.run(calibrate, timeout_s=0.3, what="pricing")
        # The slot comes back once the fit has read the flag.
        assert await asyncio.to_thread(slots.acquire, True, 2.0)
        slots.release()
        return timed_out.value

    first = asyncio.run(ask())
    assert first.status_code == 408
    assert (
        f"Pricing timed out after 0.3 seconds, during the calibration of {label}."
        in (first.detail)
    )
    assert first.detail.endswith("choose another model.")
    assert "Reduce paths" not in first.detail
    assert not cache()._values
    # Asked again, the fit runs again: a stop was not kept as a refusal.
    asyncio.run(ask())
    assert len(started) == 2


def test_a_timed_out_rough_bergomi_fit_ends_and_answers_the_next_request(monkeypatch):
    """Its fit is as long as the route's timeout: stopped, every request would
    be answered 408 for ever."""
    slots = threading.BoundedSemaphore(1)
    monkeypatch.setattr(compute_slots, "slots", slots)
    saved, fits = [], []
    monkeypatch.setattr(rough_vol, "_load", lambda key: None)
    monkeypatch.setattr(rough_vol, "_save", lambda key, rv: saved.append(rv))

    def fit(*args, cancel=None, **kwargs):
        fits.append(1)
        for _ in range(12):  # 0.6 s, twice the timeout
            if cancel is not None and cancel():
                raise qm.CalibrationStopped("stopped")
            time.sleep(0.05)
        return {**_refused_fit("rough_bergomi"), "iv_rmse": 0.005, "iv_worst": 0.01}

    monkeypatch.setattr(qm, "calibrate_rough_bergomi", fit)

    async def ask():
        return await compute_slots.run(
            rough_vol.calibrate, rough_market(), timeout_s=0.3, what="pricing"
        )

    async def twice():
        with pytest.raises(HTTPException) as timed_out:
            await ask()
        assert await asyncio.to_thread(slots.acquire, True, 5.0)
        slots.release()
        return timed_out.value, await ask()

    first, second = asyncio.run(twice())
    assert first.status_code == 408
    assert first.detail == (
        "Pricing timed out after 0.3 seconds, during the calibration of rough "
        "Bergomi to the TEST surface. It goes on and its result is kept: retry "
        "in a few seconds, or choose another model."
    )
    assert second.H == 0.1 and saved == [second]
    assert len(fits) == 1


def _timeout_detail(job, what):
    """The 408 of `job`, which ends at the flag."""
    with pytest.raises(HTTPException) as timed_out:
        asyncio.run(compute_slots.run(job, timeout_s=0.3, what=what))
    assert timed_out.value.status_code == 408
    return timed_out.value.detail


def _wait_for_the_flag():
    for _ in range(500):  # 10 s, so that a flag never set fails, not hangs
        cancellation.check()
        time.sleep(0.02)
    raise AssertionError("never told to stop")


@pytest.mark.parametrize(
    "what, says",
    [
        ("pricing", "choose another model"),
        ("simulation", "choose another model"),
        ("valuation", "retry to go on from there, or make the request smaller"),
        ("stress test", "retry to go on from there, or make the request smaller"),
    ],
)
def test_the_advice_is_one_the_route_can_follow(what, says, monkeypatch):
    monkeypatch.setattr(compute_slots, "slots", threading.BoundedSemaphore(1))

    def job():
        with cancellation.calibrating("Heston to the TEST surface"):
            _wait_for_the_flag()

    detail = _timeout_detail(job, what)
    assert "during the calibration of Heston to the TEST surface." in detail
    assert detail.endswith(says + ".")
    assert ("model" in detail) == (what in ("pricing", "simulation"))


@pytest.mark.parametrize("first_ends_first", [True, False])
def test_overlapping_calibrations_of_a_valuation_are_named_while_they_run(
    first_ends_first,
):
    """The threads of a portfolio valuation share the flag, and their fits
    overlap: an ended one must not be named, nor hide one still running."""
    flag = cancellation.Flag()
    entered = {what: threading.Event() for what in "AB"}
    leave = {what: threading.Event() for what in "AB"}

    def calibrate(what):
        with cancellation.calibrating(what):
            entered[what].set()
            assert leave[what].wait(10.0)

    def end(what):
        leave[what].set()
        threads[what].join(10.0)

    threads = {
        what: threading.Thread(
            target=cancellation.run_with, args=(flag, calibrate, what), daemon=True
        )
        for what in "AB"
    }
    for what in "AB":
        threads[what].start()
        assert entered[what].wait(10.0)
    assert flag.calibrating.what == "B"
    ends, stays = "AB" if first_ends_first else "BA"
    end(ends)
    assert flag.calibrating.what == stays
    end(stays)
    assert flag.calibrating is None


def test_a_timeout_after_the_calibration_keeps_its_advice(monkeypatch):
    monkeypatch.setattr(compute_slots, "slots", threading.BoundedSemaphore(1))

    def price():
        with cancellation.calibrating("Heston to the TEST surface"):
            pass
        _wait_for_the_flag()

    assert _timeout_detail(price, "pricing") == (
        "Pricing timed out after 0.3 seconds. Reduce paths or grid steps and retry."
    )


def _refused_fit(name):
    if name == "rough_bergomi":
        return dict(
            model_vol_errors=[0.001],
            xi_times=[0.1, 0.25],
            xi_values=[0.04, 0.04],
            xi_floored=0,
            H=0.1,
            eta=1.5,
            rho=-0.7,
            iv_rmse=0.2,
            iv_worst=0.4,
            n_quotes=20,
            n_unpriced=0,
            converged=True,
        )
    return {
        **_fit(0.173),
        "n_unpriced": 0,
        "iv_errors": [0.1] * 19,
        "converged": True,
    }


@pytest.mark.parametrize("name", CALIBRATIONS)
@pytest.mark.parametrize("how", ["poor fit", "invalid input", "passing fault"])
def test_only_a_refusal_of_the_surface_is_kept(name, how, monkeypatch):
    native, calibrate, _, _ = CALIBRATIONS[name]
    calls = []

    def fit(*args, **kwargs):
        calls.append(1)
        if how == "invalid input":
            raise qm.InvalidInput("a vol is not positive")
        if how == "passing fault":
            raise RuntimeError("Resource temporarily unavailable")
        return _refused_fit(name)

    monkeypatch.setattr(qm, native, fit)
    raised = []
    for _ in range(3):
        with pytest.raises(
            (sv.CalibrationUnavailable, rough_vol.RoughCalibrationUnavailable)
        ) as refused:
            calibrate()
        raised.append(refused.value)
    assert len({str(e) for e in raised}) == 1
    assert len({id(e) for e in raised}) == 3  # never the same exception twice
    assert len(calls) == (3 if how == "passing fault" else 1)


def test_the_cache_keeps_the_named_refusals_only():
    cache: KeyedCache[int] = KeyedCache(2)
    calls = []

    def fails(exc):
        def compute():
            calls.append(exc)
            raise exc

        return compute

    for _ in range(2):
        with pytest.raises(KeyError):
            cache.get("a", fails(KeyError("no")), refusals=(KeyError,))
    assert len(calls) == 1
    for _ in range(2):
        with pytest.raises(cancellation.Cancelled):
            cache.get("b", fails(cancellation.Cancelled("stop")), refusals=(KeyError,))
    assert len(calls) == 3
    assert cache.get("b", lambda: 7) == 7
    assert not cache._locks  # neither a refusal nor a value leaves its lock
