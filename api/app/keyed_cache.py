"""A small in-process cache for costly, deterministic computations keyed by
their inputs: least recently used entries go first, and two threads asking
for the same missing key compute it once (the second waits for the first).

A computation that raises leaves nothing behind, with one exception: a
`refusals` type, by which the computation says that these inputs will always
be refused (issue #846). Only name there an exception that depends on the key
alone. Never a stop (cancellation.Cancelled), nor a fault that may pass."""

from __future__ import annotations

import threading
from collections import OrderedDict
from typing import Callable, Dict, Generic, Hashable, Tuple, Type, TypeVar, Union

V = TypeVar("V")


class _Refusal:
    """A refusal kept by its type and arguments: a new exception is raised
    each time, as raising one again would grow its traceback and share it
    between threads."""

    def __init__(self, exc: Exception) -> None:
        self._type, self._args = type(exc), exc.args

    def again(self) -> Exception:
        return self._type(*self._args)


class KeyedCache(Generic[V]):
    def __init__(self, size: int) -> None:
        self._size = size
        self._values: "OrderedDict[Hashable, Union[V, _Refusal]]" = OrderedDict()
        self._locks: Dict[Hashable, threading.Lock] = {}
        self._guard = threading.Lock()

    def get(
        self,
        key: Hashable,
        compute: Callable[[], V],
        refusals: Tuple[Type[Exception], ...] = (),
    ) -> V:
        found = self._get(key, compute, refusals)
        if isinstance(found, _Refusal):
            raise found.again()
        return found

    def _get(
        self,
        key: Hashable,
        compute: Callable[[], V],
        refusals: Tuple[Type[Exception], ...],
    ) -> Union[V, _Refusal]:
        with self._guard:
            if key in self._values:
                self._values.move_to_end(key)
                return self._values[key]
            lock = self._locks.setdefault(key, threading.Lock())
        with lock:
            with self._guard:
                if key in self._values:
                    return self._values[key]
            value: Union[V, _Refusal]
            try:
                value = compute()
            except refusals as exc:
                value = _Refusal(exc)
            with self._guard:
                self._values[key] = value
                while len(self._values) > self._size:
                    self._values.popitem(last=False)
                self._locks.pop(key, None)
            return value

    def clear(self) -> None:
        with self._guard:
            self._values.clear()
