"""Long runs keep the context of the request that asked for them (#860): their
audit events name its user, its id and its IP hash."""

from __future__ import annotations

import threading

import pytest
from fastapi import FastAPI
from fastapi.testclient import TestClient

from api.app import tasks
from api.app.audit.emit import emit
from api.app.audit.ip_hash import hash_ip
from api.app.audit.middleware import AuditMiddleware
from api.app.audit.payloads import AuthEventPayload, AuthOutcome
from api.app.audit.sinks import (
    InMemorySink,
    reset_sink_for_testing,
    set_sink_for_testing,
)
from api.app.auth import register_user
from api.app.request_context import current_ip_hash, current_username

WAIT_S = 10.0


@pytest.fixture
def sink():
    memory = InMemorySink()
    set_sink_for_testing(memory)
    yield memory
    reset_sink_for_testing()


def test_the_audit_event_of_a_long_run_names_the_request_that_asked(sink):
    """The task is held until its request, and another user's, have been
    answered: the context comes from `submit`, not from who runs last."""
    app = FastAPI()
    app.add_middleware(AuditMiddleware)
    release, done = threading.Event(), threading.Event()
    seen_in_run = []

    def run(_task):
        assert release.wait(WAIT_S)
        seen_in_run.append((current_username(), current_ip_hash()))

    def on_done(_result):
        emit(
            "test.long_run",
            AuthEventPayload(outcome=AuthOutcome.LOGIN_OK, ip_hash=current_ip_hash()),
        )
        done.set()

    @app.post("/long")
    async def long_run():
        tasks.submit("test", run, on_done=on_done)

    @app.get("/other")
    async def other():
        return None

    def bearer(user):
        token = register_user(user, "a-long-password").token
        return {"Authorization": f"Bearer {token}"}

    with TestClient(app, client=("203.0.113.7", 1234)) as client:
        asked = client.post("/long", headers=bearer("alice"))
        client.get("/other", headers=bearer("bob"))
    release.set()
    assert done.wait(WAIT_S)

    (event,) = [e for e in sink.events if e.type == "test.long_run"]
    assert event.username == "alice"
    assert event.request_id == asked.headers["X-Request-ID"]
    assert event.payload["ip_hash"] == hash_ip("203.0.113.7")
    assert seen_in_run == [("alice", hash_ip("203.0.113.7"))]


def test_a_run_does_not_leave_its_context_to_the_next_one(sink):
    """One worker thread serves every task: an anonymous run after a named one
    stays anonymous."""
    from api.app.request_context import reset_request_context, set_request_context

    seen, done = [], threading.Event()
    set_request_context(request_id="req_1", ip_hash="h", username="alice")
    try:
        tasks.submit("test", lambda _t: seen.append(current_username()))
    finally:
        reset_request_context()
    tasks.submit(
        "test",
        lambda _t: seen.append(current_username()),
        on_done=lambda _r: done.set(),
    )
    assert done.wait(WAIT_S)
    assert seen == ["alice", None]


def test_an_internal_failure_is_told_in_general_words_only():
    """The page shows the text and the assistant is given it."""

    class ForTheUser(ValueError):
        user_facing = True

    def ends_with(exc):
        def run(_task):
            raise exc

        task = tasks.submit("test", run)
        tasks._executor.submit(int).result(timeout=WAIT_S)
        return tasks.get(task.id).error

    assert ends_with(ForTheUser("no such root")) == "no such root"
    assert ends_with(RuntimeError("host=10.0.0.1")) == tasks.INTERNAL_FAILURE
