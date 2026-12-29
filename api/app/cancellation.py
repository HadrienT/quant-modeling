"""Stop a pricing nobody waits for any more (issue #347).

A pricing route answers 408 after its timeout, but Python cannot stop the
worker thread from outside, and the C++ engines do not poll for a stop: the
computation used to run to its end, holding its memory and its CPU or GPU,
while the user retried beside it -- what OOM-killed production on
2026-11-20. So the route gives the thread a flag, sets it when it answers
408, and the pricing checks it at the points where it can stop cleanly:
between the runs a pricing chains (a precision target's pilot, cost and
final runs; a price run and a risks run; a convergence ladder; the bumps of
the greeks and of a risk profile). A run already inside the C++ finishes,
and no further one starts, unless it takes `cancel` (below).
So a pricing that plans its own runs also learns when
the route gives up (time_left), and sizes them to end before it; a multilevel
run, which plans its own levels inside the C++, gets that time as its
time_limit and stops there (engine_time_limit, issue #383).

A calibration to the market does stop inside the C++ (issue #846): run through
stoppable(), its optimiser reads the flag at every iteration. So does a
script's simulation on the CPU (issue #981), about every 50 ms; on the GPU it
still runs to its end. calibrating() names a calibration, so that the 408 says what took the time. Rough Bergomi's is named
but not stopped (rough_vol.py says why).
"""

from __future__ import annotations

import contextvars
import threading
import time
from contextlib import contextmanager
from dataclasses import dataclass
from typing import Callable, Iterator, List, Optional, TypeVar

_T = TypeVar("_T")


@dataclass(frozen=True, eq=False)  # compared by identity: two may be alike
class Calibration:
    """A calibration in progress: its name, and whether it stops when its
    route gives up or runs to its end and is kept."""

    what: str
    stops: bool


class Flag(threading.Event):
    """A pricing's cancellation flag, and what it is calibrating. A portfolio
    valuation shares one between its threads (bind), whose calibrations
    overlap and end in any order: each adds and removes its own."""

    def __init__(self) -> None:
        super().__init__()
        self._running: List[Calibration] = []
        self._guard = threading.Lock()

    def begin(self, calibration: Calibration) -> None:
        with self._guard:
            self._running.append(calibration)

    def end(self, calibration: Calibration) -> None:
        with self._guard:
            self._running.remove(calibration)

    @property
    def calibrating(self) -> Optional[Calibration]:
        """The calibration in progress, the last begun of several."""
        with self._guard:
            return self._running[-1] if self._running else None


#: The flag of the pricing running in this thread (None outside a route).
_CURRENT: contextvars.ContextVar[Optional[threading.Event]] = contextvars.ContextVar(
    "qm_pricing_cancel", default=None
)


#: When the route answers 408 (time.perf_counter()), None outside a route.
_DEADLINE: contextvars.ContextVar[Optional[float]] = contextvars.ContextVar(
    "qm_pricing_deadline", default=None
)


class Cancelled(Exception):
    """The route already answered (408): the pricing stops at this point."""


def check() -> None:
    """Raise Cancelled if the pricing in progress was abandoned."""
    flag = _CURRENT.get()
    if flag is not None and flag.is_set():
        raise Cancelled("the pricing was abandoned after its timeout")


@contextmanager
def calibrating(what: str, stops: bool = True) -> Iterator[None]:
    """While the block runs, the pricing is calibrating `what` ("Heston to
    the SPY surface"): the route names it if it gives up meanwhile.
    `stops=False`: the fit does not read the flag, it ends and is kept."""
    flag = _CURRENT.get()
    if not isinstance(flag, Flag):
        yield
        return
    calibration = Calibration(what, stops)
    flag.begin(calibration)
    try:
        yield
    finally:
        flag.end(calibration)


def stoppable(fit: Callable[..., _T], *args, **kwargs) -> _T:
    """`fit(*args, **kwargs)`, a calibration of the quantmodeling module, or
    its price_script, that takes `cancel`: the C++ reads the pricing's flag as
    it goes, and an abandoned one ends in Cancelled. Outside a route there is
    no flag and the call is unchanged."""
    flag = _CURRENT.get()
    if flag is None:
        return fit(*args, **kwargs)
    import quantmodeling as qm

    try:
        return fit(*args, cancel=flag.is_set, **kwargs)
    except qm.CalibrationStopped as exc:
        raise Cancelled("the calibration was abandoned after its timeout") from exc
    except qm.SimulationStopped as exc:
        raise Cancelled("the simulation was abandoned after its timeout") from exc


def time_left() -> Optional[float]:
    """Seconds before the route answers 408, None outside a route. A pricing
    that plans its own runs (a precision target) plans within it: a run
    sized past it would outlive the answer, and no check can stop a run
    already in the C++."""
    deadline = _DEADLINE.get()
    return None if deadline is None else deadline - time.perf_counter()


def engine_time_limit() -> float:
    """time_left() as the C++ engines take it (price_script's time_limit):
    seconds, 0 outside a route (no limit), a millisecond once the route has
    already given up."""
    left = time_left()
    return 0.0 if left is None else max(left, 1e-3)


def run_with(
    flag: threading.Event,
    fn: Callable[..., _T],
    *args,
    deadline: Optional[float] = None,
) -> _T:
    """`fn(*args)` with `flag` as the pricing's cancellation flag and
    `deadline` (time.perf_counter()) as when its route gives up."""
    token = _CURRENT.set(flag)
    token_d = _DEADLINE.set(deadline) if deadline is not None else None
    try:
        return fn(*args)
    finally:
        if token_d is not None:
            _DEADLINE.reset(token_d)
        _CURRENT.reset(token)


def bind(fn: Callable[..., _T]) -> Callable[..., _T]:
    """`fn` for another thread (a ThreadPoolExecutor's, which does not carry
    the caller's context): it checks the caller's flag before it runs."""
    flag, deadline = _CURRENT.get(), _DEADLINE.get()
    if flag is None:
        return fn

    def bound(*args, **kwargs):
        if flag.is_set():
            raise Cancelled("the pricing was abandoned after its timeout")
        return run_with(flag, lambda: fn(*args, **kwargs), deadline=deadline)

    return bound
