"""What bounds the account routes: the lengths, the rates, and the thread the
password hash runs on.

Run from the repo root:  pytest api/tests/test_auth_limits.py
"""

from __future__ import annotations

import asyncio
import threading
from concurrent.futures import ThreadPoolExecutor

import pytest
from fastapi.testclient import TestClient

from api.app import auth
from api.app.main import app
from api.app.request_context import current_ip_hash, set_request_context

PASSWORD = "correct-horse"


def _client(address: str = "198.51.100.1") -> TestClient:
    return TestClient(app, client=(address, 50000))


@pytest.fixture
def cheap_hash(monkeypatch):
    """bcrypt without its cost, for the tests that count requests."""
    monkeypatch.setattr(auth, "_hash_password", lambda p: "hash:" + p)
    monkeypatch.setattr(auth, "_verify_password", lambda p, h: h == "hash:" + p)


def _register(client, name, password=PASSWORD):
    return client.post(
        "/api/auth/register", json={"username": name, "password": password}
    )


def _login(client, name, password=PASSWORD):
    return client.post("/api/auth/login", json={"username": name, "password": password})


def test_the_hash_leaves_the_event_loop_free(monkeypatch):
    """The loop answers something else while a registration hashes."""
    hashing, done = threading.Event(), threading.Event()

    def slow_hash(password):
        hashing.set()
        assert done.wait(10)
        return "hash"

    monkeypatch.setattr(auth, "_hash_password", slow_hash)

    async def run():
        task = asyncio.create_task(auth.off_loop(auth.register_user, "ann", PASSWORD))
        while not hashing.is_set():
            await asyncio.sleep(0.005)
        assert not task.done()
        done.set()
        return await task

    assert asyncio.run(run()).username == "ann"


def test_the_request_context_follows_onto_the_thread():
    async def run():
        set_request_context(request_id="r", ip_hash="abc", username=None)
        return await auth.off_loop(current_ip_hash)

    assert asyncio.run(run()) == "abc"


def test_concurrent_registrations_are_all_kept(cheap_hash, monkeypatch):
    monkeypatch.setattr(auth._REGISTER_PER_ADDRESS, "limit", 100)
    names = [f"user{k}" for k in range(40)]
    with ThreadPoolExecutor(8) as pool:
        list(pool.map(lambda n: auth.register_user(n, PASSWORD), names))
    assert sorted(auth._load_users()) == sorted(names)


def test_registrations_are_bounded_per_address(cheap_hash):
    client = _client()
    limit = auth._REGISTER_PER_ADDRESS.limit
    codes = [_register(client, f"user{k}").status_code for k in range(limit + 1)]
    assert codes == [201] * limit + [429]
    # Another address is not concerned.
    assert _register(_client("198.51.100.2"), "other").status_code == 201


def test_names_taken_count_as_registrations(cheap_hash):
    client = _client()
    limit = auth._REGISTER_PER_ADDRESS.limit
    codes = [_register(client, "alice").status_code for _ in range(limit + 1)]
    assert codes == [201] + [409] * (limit - 1) + [429]


def test_failures_from_one_address_do_not_shut_the_owner_out(cheap_hash):
    owner, other = _client(), _client("198.51.100.2")
    assert _register(owner, "alice").status_code == 201
    codes = {_login(other, "alice", "wrong-password").status_code for _ in range(12)}
    assert codes == {401, 429}
    assert _login(owner, "alice").status_code == 200


def test_sign_ins_are_bounded_per_address_over_all_accounts(cheap_hash):
    client = _client()
    limit = auth._LOGIN_PER_ADDRESS.limit
    codes = [_login(client, f"user{k}").status_code for k in range(limit + 1)]
    assert codes == [401] * limit + [429]
    # The refused one left no key of its own.
    assert len(auth._LOGIN_PER_PAIR._hits) == limit
    assert len(auth._LOGIN_PER_ACCOUNT._hits) == limit


def test_a_forgotten_key_frees_its_memory(monkeypatch):
    limit = auth._SlidingLimit(2, 10)
    now = [100.0]
    monkeypatch.setattr(auth.time, "monotonic", lambda: now[0])
    limit._swept = now[0]
    assert [limit.hit("a") for _ in range(3)] == [True, True, False]
    now[0] += 11
    assert limit.hit("b") and "a" not in limit._hits
    assert limit.hit("a")


@pytest.mark.parametrize(
    "name, password",
    [("x" * 65, PASSWORD), ("ann", "x" * 73), ("ann", "\u00e9" * 37)],
)
def test_lengths_are_bounded(name, password):
    client = _client()
    assert _register(client, name, password).status_code == 400
    assert _login(client, name, password).status_code == 401
    assert auth._load_users() == {}


def test_an_account_older_than_the_limit_on_names_still_signs_in(
    cheap_hash, monkeypatch
):
    client, name = _client(), "x" * 100
    with monkeypatch.context() as before:
        before.setattr(auth, "MAX_USERNAME_LEN", 200)
        assert _register(client, name).status_code == 201
    assert _login(client, name).status_code == 200
    assert _login(client, "x" * 1025).status_code == 401


def test_the_longest_password_works():
    client = _client()
    longest = "\u00e9" * 36
    assert _register(client, "ann", longest).status_code == 201
    assert _login(client, "ann", longest).status_code == 200


def test_a_listed_name_is_not_open_to_registration(cheap_hash, monkeypatch):
    monkeypatch.setenv("QM_ADMIN_USERS", "Boss, google:123")
    client = _client()
    r = _register(client, "boss")
    assert r.status_code == 409
    # The same answer as for a name that is taken.
    assert _register(client, "alice").status_code == 201
    assert _register(client, "alice").json() == r.json()
