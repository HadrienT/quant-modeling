"""Router — the assistants (chat with Claude).

POST /api/assistant/scripting/chat   payoff scripts (Server-Sent Events)
POST /api/assistant/strategy/chat    backtest strategy scripts, issue #622 (SSE)
GET  /api/assistant/status           is the assistant configured and reachable

Both assistants share the model, its configuration, the status, the
concurrency slots and the visitors' daily allowance: a visitor's free
questions are counted across the two, as each one is billed alike.

The model is Claude through the Anthropic API (assistant/llm.py, issue #337);
this route adds what a raw chat lacks: the DSL prompt, and a check of every
script the model writes against the real parser before the user sees it
(assistant/agent.py). Each check smoke-prices the script on this server, so
concurrent chats are capped and the surplus is told to retry rather than
queued.

The production app is public through the tunnel and every question is billed
to the owner's API account, so a visitor who is not signed in only gets a few
questions a day (assistant/quota.py, issue #175): past them the route answers
429 with the code `anonymous_quota_exhausted`, which the page turns into a
sign-in prompt. Signed-in users are not counted, and one slot is always kept
for them.
"""

from __future__ import annotations

import json
import threading
import time
from datetime import datetime, timezone
from typing import Callable, Iterator, Literal, Optional

from fastapi import APIRouter, Depends, HTTPException
from fastapi.responses import StreamingResponse
from starlette.background import BackgroundTask

from ..assistant.agent import run_assistant
from ..assistant import quota
from ..assistant.llm import (
    ClaudeClient,
    LLMBillingBlocked,
    LLMError,
    LLMNotConfigured,
)
from ..assistant.schemas import AssistantStatusResponse, ScriptingChatRequest
from ..assistant.strategy.agent import run_strategy_assistant
from ..assistant.strategy.schemas import StrategyChatRequest
from ..backtest.options import OptionHistory, histories
from ..db import StoreUnavailable
from ..audit import emit
from ..audit.payloads import AssistantChatPayload, AssistantOutcome
from ..auth import optional_user
from ..cache import TTLCache
from ..request_context import current_ip_hash

router = APIRouter(prefix="/api/assistant", tags=["assistant"])

_MAX_CONCURRENT_CHATS = 2
_slots = threading.BoundedSemaphore(_MAX_CONCURRENT_CHATS)
# Visitors who are not signed in never hold every slot: one stays free for
# signed-in users.
_anonymous_slots = threading.BoundedSemaphore(_MAX_CONCURRENT_CHATS - 1)
_anonymous_quota = quota.from_env()

ANONYMOUS_QUOTA_CODE = "anonymous_quota_exhausted"


class AnonymousQuotaExhausted(HTTPException):
    """A 429 the page can tell apart from "both slots busy": `code` replaces
    the generic `rate_limited` in the error body (main.py)."""

    code = ANONYMOUS_QUOTA_CODE

    def __init__(self, scope: str):
        super().__init__(
            status_code=429,
            detail=(
                "You have used today's free questions. Sign in to continue."
                if scope == "visitor"
                else "Today's free questions for visitors are used up. "
                "Sign in to continue."
            ),
        )


# The status is public (the page shows it before anyone signs in) and each
# probe is a request to the Anthropic API: answered from a short cache, so the
# route cannot be used to hammer it.
_STATUS_CACHE = TTLCache[str, AssistantStatusResponse](max_size=1, ttl_seconds=15)


def _probe() -> AssistantStatusResponse:
    client = ClaudeClient.from_env()
    now = datetime.now(timezone.utc)
    try:
        client.probe()
    except LLMNotConfigured as exc:
        return AssistantStatusResponse(
            state="down",
            model=client.model,
            configured=False,
            detail=str(exc),
            checked_at=now,
        )
    except LLMBillingBlocked as exc:
        # Says nothing about the owner's account to visitors.
        return AssistantStatusResponse(
            state="down",
            model=client.model,
            configured=True,
            detail=f"{exc} Retry later.",
            checked_at=now,
        )
    except LLMError as exc:
        # The message is already safe to show; the cause is in the logs.
        return AssistantStatusResponse(
            state="down",
            model=client.model,
            configured=True,
            detail=f"{exc} The assistant is offline.",
            checked_at=now,
        )
    return AssistantStatusResponse(
        state="up",
        model=client.model,
        configured=True,
        detail="The assistant is online.",
        checked_at=now,
    )


@router.get("/status", response_model=AssistantStatusResponse)
def assistant_status_endpoint() -> AssistantStatusResponse:
    cached = _STATUS_CACHE.get("status")
    if cached is not None:
        return cached
    status = _probe()
    _STATUS_CACHE.set("status", status)
    return status


def _sse(event: dict) -> str:
    return f"data: {json.dumps(event, ensure_ascii=False)}\n\n"


def _once(release: Callable[[], None]) -> Callable[[], None]:
    """A slot must be freed exactly once, whichever of the stream's `finally`
    or the response's background task gets there first (a generator that was
    never started never runs its `finally`)."""
    lock = threading.Lock()
    done = False

    def run() -> None:
        nonlocal done
        with lock:
            if done:
                return
            done = True
        release()

    return run


def _stream(
    assistant: Literal["scripting", "strategy"],
    run: Callable[[], Iterator[dict]],
    turns: int,
    has_script: bool,
    has_error: bool,
    release: Callable[[], None],
    username: Optional[str],
    remaining: Optional[int] = None,
) -> Iterator[str]:
    start = time.perf_counter()
    proposed = valid = 0
    failed = False
    try:
        if remaining is not None:
            yield _sse({"type": "quota", "remaining": remaining})
        for event in run():
            # A `retry` is a draft the checks rejected; a `script` is the one
            # shown to the user, valid or not.
            if event["type"] in ("script", "retry"):
                proposed += 1
                valid += event["type"] == "script" and bool(event.get("valid"))
            failed = failed or event["type"] == "error"
            yield _sse(event)
    finally:
        release()
        # Metadata only, never the conversation (blueprint WP 18 §7).
        emit(
            "assistant.chat",
            AssistantChatPayload(
                outcome=(
                    AssistantOutcome.FAILED if failed else AssistantOutcome.COMPLETED
                ),
                turns=turns,
                has_script=has_script,
                has_error=has_error,
                duration_ms=(time.perf_counter() - start) * 1000,
                scripts_proposed=proposed,
                scripts_valid=valid,
                assistant=assistant,
            ),
            username=username,
        )


def _admit(user: Optional[str]) -> tuple[Callable[[], None], Optional[int]]:
    """A slot, and for a visitor one of the day's free questions: the
    release of the slot (to call exactly once) and the questions left."""
    held = [_slots] if user else [_anonymous_slots, _slots]
    acquired: list[threading.BoundedSemaphore] = []

    def free() -> None:
        for slot in acquired:
            slot.release()

    for slot in held:
        if not slot.acquire(blocking=False):
            free()
            raise HTTPException(
                status_code=429,
                detail="The assistant is busy with other requests. Retry in a moment.",
            )
        acquired.append(slot)
    remaining: Optional[int] = None
    if user is None:
        # Counted once a slot is held: a "busy" answer costs the visitor nothing.
        try:
            remaining = _anonymous_quota.consume(current_ip_hash())
        except quota.QuotaExhausted as exc:
            free()
            raise AnonymousQuotaExhausted(exc.scope) from None
    return _once(free), remaining


def _respond(stream: Callable[..., Iterator[str]], user: Optional[str]):
    release, remaining = _admit(user)
    return StreamingResponse(
        stream(release, user, remaining),
        media_type="text/event-stream",
        headers={"Cache-Control": "no-cache", "X-Accel-Buffering": "no"},
        background=BackgroundTask(release),
    )


_RESPONSES = {
    429: {
        "description": (
            "`rate_limited`: the assistant slots are busy, retry. "
            "`anonymous_quota_exhausted`: a visitor who is not signed in "
            "has used the day's free questions, sign in."
        )
    },
}


@router.post(
    "/scripting/chat",
    response_class=StreamingResponse,
    responses={
        200: {
            "description": "text/event-stream of ScriptingChatEvent payloads.",
            "content": {"text/event-stream": {"schema": {"type": "string"}}},
        },
        **_RESPONSES,
    },
)
def scripting_chat_endpoint(
    req: ScriptingChatRequest, user: Optional[str] = Depends(optional_user)
) -> StreamingResponse:
    def run() -> Iterator[dict]:
        return run_assistant(
            model=ClaudeClient.from_env(),
            history=[m.model_dump() for m in req.messages],
            valuation_date=req.valuation_date.isoformat(),
            day_count=req.day_count,
            current_script=req.current_script,
            last_error=req.last_error,
        )

    return _respond(
        lambda release, username, remaining: _stream(
            "scripting",
            run,
            len(req.messages),
            bool(req.current_script),
            bool(req.last_error),
            release,
            username,
            remaining,
        ),
        user,
    )


def _option_histories() -> Optional[list[OptionHistory]]:
    """What option strategies can run on; None when the database does not say,
    so that a strategy on stocks is still answered."""
    try:
        return histories()
    except StoreUnavailable:
        return None


@router.post(
    "/strategy/chat",
    response_class=StreamingResponse,
    responses={
        200: {
            "description": "text/event-stream of StrategyChatEvent payloads "
            "(api/app/assistant/strategy/schemas.py).",
            "content": {"text/event-stream": {"schema": {"type": "string"}}},
        },
        **_RESPONSES,
    },
)
def strategy_chat_endpoint(
    req: StrategyChatRequest, user: Optional[str] = Depends(optional_user)
) -> StreamingResponse:
    """A sentence becomes a quant-backtest strategy script, checked by the
    engine and read back by it; or a question, when the sentence leaves a
    choice open (issue 622). The model never runs anything."""

    def run() -> Iterator[dict]:
        return run_strategy_assistant(
            model=ClaudeClient.from_env(),
            history=[m.model_dump() for m in req.messages],
            current_script=req.current_script,
            period=req.period,
            histories=_option_histories(),
        )

    return _respond(
        lambda release, username, remaining: _stream(
            "strategy",
            run,
            len(req.messages),
            bool(req.current_script),
            False,
            release,
            username,
            remaining,
        ),
        user,
    )
