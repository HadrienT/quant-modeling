"""The bounds of TTLCache: a number of entries and, when asked, bytes."""

import pytest

from app.cache import TTLCache


def test_the_oldest_entries_leave_when_the_bytes_run_out():
    cache = TTLCache(max_size=10, max_bytes=100, size_of=len)
    cache.set("a", b"x" * 40)
    cache.set("b", b"x" * 40)
    assert cache.get("a") is not None  # now the most recently used
    cache.set("c", b"x" * 40)
    assert cache.get("b") is None
    assert cache.get("a") is not None and cache.get("c") is not None


def test_an_entry_replaced_counts_once():
    cache = TTLCache(max_size=10, max_bytes=100, size_of=len)
    for _ in range(5):
        cache.set("a", b"x" * 60)
    cache.set("b", b"x" * 40)
    assert cache.get("a") is not None and cache.get("b") is not None


def test_an_entry_larger_than_the_cache_is_not_kept():
    cache = TTLCache(max_size=10, max_bytes=100, size_of=len)
    cache.set("a", b"x" * 101)
    assert cache.get("a") is None


def test_the_number_of_entries_still_bounds_it():
    cache = TTLCache(max_size=2)
    for key in "abc":
        cache.set(key, 1)
    assert [cache.get(key) for key in "abc"] == [None, 1, 1]


def test_bytes_need_a_measure():
    with pytest.raises(ValueError):
        TTLCache(max_bytes=100)
