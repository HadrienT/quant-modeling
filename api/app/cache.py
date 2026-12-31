import time
from collections import OrderedDict
from threading import Lock
from typing import Callable, Generic, Optional, Tuple, TypeVar

K = TypeVar("K")
V = TypeVar("V")


class TTLCache(Generic[K, V]):
    def __init__(
        self,
        max_size: int = 256,
        ttl_seconds: int = 60,
        max_bytes: Optional[int] = None,
        size_of: Optional[Callable[[V], int]] = None,
    ) -> None:
        """With `max_bytes`, the entries also hold at most that much, each
        counted by `size_of`; one larger than all of it is not kept."""
        if (max_bytes is None) != (size_of is None):
            raise ValueError("max_bytes and size_of go together")
        self._max_bytes = max_bytes
        self._size_of = size_of
        self._max_size = max_size
        self._ttl_seconds = ttl_seconds
        self._store: "OrderedDict[K, Tuple[float, V]]" = OrderedDict()
        self._lock = Lock()

    def get(self, key: K) -> Optional[V]:
        now = time.time()
        with self._lock:
            if key not in self._store:
                return None
            expires_at, value = self._store[key]
            if expires_at <= now:
                self._store.pop(key, None)
                return None
            self._store.move_to_end(key)
            return value

    def set(self, key: K, value: V) -> None:
        expires_at = time.time() + self._ttl_seconds
        with self._lock:
            self._store[key] = (expires_at, value)
            self._store.move_to_end(key)
            while len(self._store) > self._max_size or self._too_large():
                self._store.popitem(last=False)

    def _too_large(self) -> bool:
        if self._max_bytes is None or self._size_of is None:
            return False
        held = sum(self._size_of(value) for _, value in self._store.values())
        return held > self._max_bytes
