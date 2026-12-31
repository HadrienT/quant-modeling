"""Computing slots shared by every heavy route (issues #347, #358).

The pricing routes, and since #358 the xVA, simulation, local-vol surface
and portfolio valuation routes, compute in one pool of QM_PRICING_SLOTS
slots. Without a bound every request ran at once on the container's 2 CPUs
and 2 GB, each slower and all their memory added up -- and a bound on the
pricings alone still let an xVA or a portfolio history run beside three of
them.

`run()` gives a request its slot, its timeout and its cancellation flag:

- no slot within QM_PRICING_SLOT_WAIT_S (10 s): 429, the server is busy;
- past its timeout, counted from when it has its slot: 408, and the flag is
  set, so the computation stops at its next check (cancellation.py) instead
  of running on with nobody waiting; it keeps its slot until it has stopped;
- the computation is marked GPU-busy (gpu_pool.busy), so the idle trim of
  the GPU memory pools waits for it;
- past QM_PRICING_QUEUE requests waiting, 429 without that wait: each holds a
  thread of the pool every route shares, which the short reads need. A
  computation that finds a slot free never enters the queue, and one that
  finds the queue full tries again for QUEUE_GRACE_S, holding no thread, so
  that a burst of short requests passes.

The synchronous backtests compute in these slots too, at most BACKTESTS of
them: the engine does not read the cancellation flag, so one past its timeout
holds its slot to its end, and a slot is left for the other computations.
Those that wait for one another have a queue of their own, smaller, so that they
do not fill the one the prices wait in.

The long computations that already go through the task queue (tasks.py:
hedging and option backtests, VaR) keep their queue: they answer at once with
a task id.
"""

from __future__ import annotations

import asyncio
import os
import threading
import time
from dataclasses import dataclass
from typing import Callable, Optional, Sequence, TypeVar

from anyio import to_thread
from fastapi import HTTPException

from . import cancellation, gpu_pool
from .logging_utils import get_logger

#: A pricing's computing time, from when it has a slot, before a 408.
PRICING_TIMEOUT_S = 20.0
#: The other heavy routes' (an xVA, a portfolio's history, a calibration):
#: the front end's long timeout (LONG_TIMEOUT_MS, web/src/shared/api/client.ts),
#: past which no page waits for the answer any more. A computation that
#: finished before #358 still does; one that ran longer was already
#: abandoned by its page, and now stops instead of holding its slot.
LONG_TIMEOUT_S = 120.0
#: Computations at once (issue #347). Three: two CPU-heavy ones side by
#: side, and a third, usually on the GPU, which needs little CPU.
SLOTS = int(os.environ.get("QM_PRICING_SLOTS") or 3)
#: How long a computation waits for a slot before a 429 (the server is busy).
SLOT_WAIT_S = float(os.environ.get("QM_PRICING_SLOT_WAIT_S") or 10)
#: Held by the worker thread for as long as it computes -- past a 408 too, so
#: an abandoned computation still counts until it has stopped.
slots = threading.BoundedSemaphore(SLOTS)

#: Computations waiting for a slot; the next is refused at once. A waiting one
#: holds a thread of the pool every route shares (40), so this, the slots and
#: `parse_queue` together stay well under it.
waiting = threading.BoundedSemaphore(int(os.environ.get("QM_PRICING_QUEUE") or 16))
#: How long a computation that finds the queue full tries again.
QUEUE_GRACE_S = 0.5


@dataclass(frozen=True)
class Share:
    """One kind of computation's part of the slots, and of the queue."""

    pool: threading.BoundedSemaphore
    waiting: threading.BoundedSemaphore


#: Backtests computing at once, among the slots, and waiting (module docstring).
BACKTESTS = max(1, SLOTS - 1)
backtests = Share(
    threading.BoundedSemaphore(BACKTESTS), threading.BoundedSemaphore(BACKTESTS)
)

#: The scripts only parsed and analysed (the editor's "Validate"), one at a
#: time and beside the computing slots: a click waits for no pricing, but the
#: longest script the parser takes holds about 0.5 GB for seconds, and
#: several at once would fill the container (#981).
parses = threading.BoundedSemaphore(1)
#: Checks running or waiting their turn; the next is refused at once. Each
#: holds a thread of the pool every route shares while it waits.
parse_queue = threading.BoundedSemaphore(4)

#: The computations (`what`) whose request names a model the user can change.
#: A portfolio's valuation or stress test does not: its marks choose theirs.
MODEL_CHOICE = ("pricing", "simulation")

_T = TypeVar("_T")
logger = get_logger()


class Busy(Exception):
    """Every slot stayed taken for SLOT_WAIT_S; or, with a message, what the
    computation asked for once it had one."""


class _QueueFull(Busy):
    """No slot free, and no place left to wait for one."""


def _take(pools: Sequence[threading.BoundedSemaphore], wait_s: float) -> bool:
    """Every one of `pools` within `wait_s`, in order; or none, and False."""
    until = time.monotonic() + wait_s
    for k, pool in enumerate(pools):
        if not pool.acquire(timeout=max(0.0, until - time.monotonic())):
            _give_back(pools[:k])
            return False
    return True


def _give_back(pools: Sequence[threading.BoundedSemaphore]) -> None:
    for pool in reversed(pools):
        pool.release()


def _calibration_advice(what: str, calibration: cancellation.Calibration) -> str:
    """What a user can do about a timeout spent in a calibration."""
    if what not in MODEL_CHOICE:
        return (
            "The calibrations that ended are kept: retry to go on from there, "
            "or make the request smaller."
        )
    if not calibration.stops:
        return (
            "It goes on and its result is kept: retry in a few seconds, or "
            "choose another model."
        )
    return "Fewer paths or grid steps would not make it faster: choose another model."


async def run(
    func: Callable[..., _T],
    *args,
    slot: bool = True,
    timeout_s: Optional[float] = None,
    what: str = "computation",
    share: Optional[Share] = None,
) -> _T:
    """`func(*args)` in a worker thread, once it has one of the slots
    (`slot=False`: a parse, which takes its turn in `parses`), within
    `timeout_s` of computing (LONG_TIMEOUT_S when None). No slot within
    SLOT_WAIT_S, or too many parses waiting: 429. Past the timeout: 408, and the
    computation's cancellation flag is set, so it stops at its next check;
    it keeps its slot until it has stopped. `what` names the computation in
    the error messages ("pricing", "xVA"...). `share` (`backtests`) also bounds
    the computations of one kind; it is taken before the slot, so that waiting
    for it holds none."""
    if timeout_s is None:
        timeout_s = LONG_TIMEOUT_S
    flag = cancellation.Flag()
    loop = asyncio.get_running_loop()

    def _start_the_clock() -> None:
        try:
            timeout.reschedule(loop.time() + timeout_s)
        except RuntimeError:  # the job already finished and the block exited
            pass

    # released on the semaphore it was taken from, even if the pool is
    # replaced meanwhile (the tests do)
    pools = [slots if slot else parses]
    queues = [waiting if slot else parse_queue]
    if share is not None:
        pools.insert(0, share.pool)
        queues.insert(0, share.waiting)
    checking = "Other scripts are being checked. Retry in a few seconds."

    def compute() -> _T:
        if flag.is_set():  # abandoned while it waited
            raise cancellation.Cancelled("abandoned before it started")
        # the computing time starts now, not when the request came
        loop.call_soon_threadsafe(_start_the_clock)
        with gpu_pool.busy():
            return cancellation.run_with(
                flag, func, *args, deadline=time.perf_counter() + timeout_s
            )

    def job() -> _T:
        # a free slot is taken at once; else a place in the queue, held until
        # the computation has its slot
        if not _take(pools, 0.0):
            if not _take(queues, 0.0):
                raise _QueueFull()
            try:
                if not _take(pools, SLOT_WAIT_S):
                    raise Busy()
            finally:
                _give_back(queues)
        try:
            return compute()
        finally:
            _give_back(pools)

    def check_job() -> _T:
        # a script check keeps its place until it ends
        if not _take(queues, 0.0):
            raise Busy(checking)
        try:
            if not _take(pools, SLOT_WAIT_S):
                raise Busy(checking)
            try:
                return compute()
            finally:
                _give_back(pools)
        finally:
            _give_back(queues)

    async def answer() -> _T:
        give_up = loop.time() + QUEUE_GRACE_S
        while True:
            try:
                # abandon_on_cancel: past the timeout the answer leaves at once,
                # not when the computation has reached its next check
                return await to_thread.run_sync(
                    job if slot else check_job, abandon_on_cancel=True
                )
            except _QueueFull:
                if loop.time() >= give_up:
                    raise
                await asyncio.sleep(0.05)

    try:
        # first the wait for a slot (the job gives up on its own at
        # SLOT_WAIT_S), then the job moves the deadline
        async with asyncio.timeout(SLOT_WAIT_S + 5.0) as timeout:
            return await answer()
    except Busy as exc:
        logger.warning(
            "%s refused: %s",
            what if slot else "script check",
            str(exc) or "every slot busy",
            extra={"slots": SLOTS},
        )
        server = "pricing server" if what == "pricing" else "server"
        raise HTTPException(
            status_code=429,
            detail=str(exc)
            or f"The {server} is busy: every computing slot ({SLOTS}) is taken. "
            "Retry in a few seconds.",
        ) from exc
    except TimeoutError as exc:
        calibrating = flag.calibrating  # read first: the flag ends the block
        flag.set()
        if calibrating is not None:
            subject = "Pricing" if what == "pricing" else f"The {what}"
            detail = (
                f"{subject} timed out after {timeout_s:g} seconds, during the "
                f"calibration of {calibrating.what}. "
                f"{_calibration_advice(what, calibrating)}"
            )
        elif what == "pricing":
            detail = (
                f"Pricing timed out after {timeout_s:g} seconds. "
                "Reduce paths or grid steps and retry."
            )
        else:
            detail = (
                f"The {what} timed out after {timeout_s:g} seconds. "
                "Make the request smaller and retry."
            )
        raise HTTPException(status_code=408, detail=detail) from exc
    except BaseException:
        flag.set()  # the request went away: nobody reads the result
        raise
