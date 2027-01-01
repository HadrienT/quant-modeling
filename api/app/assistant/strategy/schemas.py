from __future__ import annotations

from datetime import date
from typing import Literal

from pydantic import BaseModel, Field, field_validator

from ..schemas import ChatMessage


class BacktestPeriod(BaseModel):
    """The dates the page holds, and the days its database covers."""

    start: date
    end: date
    first: date = Field(..., description="First day with prices.")
    last: date = Field(..., description="Last day with prices.")


class StrategyChatRequest(BaseModel):
    """One turn of the strategy assistant. The conversation lives in the
    browser: the client sends the whole history each time, plus the script it
    holds, so a follow-up ("make it quarterly") changes that script."""

    messages: list[ChatMessage] = Field(..., min_length=1, max_length=30)
    current_script: str | None = Field(None, max_length=20_000)
    period: BacktestPeriod | None = Field(
        None, description="The period the page would run a script on now."
    )

    @field_validator("messages")
    @classmethod
    def _ends_with_user(cls, v: list[ChatMessage]) -> list[ChatMessage]:
        if v[-1].role != "user":
            raise ValueError("the last message must come from the user")
        return v


class StrategyScriptError(BaseModel):
    line: int
    column: int
    message: str


class StrategyQuestion(BaseModel):
    question: str
    options: list[str]


class StrategyChatEvent(BaseModel):
    """Documentation of the SSE payloads (`data: <json>` lines) of the
    strategy assistant; FastAPI cannot type a stream.

    - quota:    first event of a visitor who is not signed in: `remaining`
                free questions left today after this one
    - delta:    `text`, a chunk of the reply
    - retry:    the draft was rejected (`errors`, located); a new draft
                follows, the client discards the text streamed so far
    - question: the assistant needs answers before it writes a script: up to
                four `questions`, each with its `options`; nothing was defaulted
    - period:   the user asked for other dates: `start` and `end` (ISO days,
                null when left as they are), for the page's fields
    - script:   the script of the reply, `valid` or not. Valid: `read_back`
                (written by the engine, never by the model), `fingerprint`,
                `warm_up`, and `universe` (`sp500_members` or `all`) or, for
                a script over options, `underlying` (the option root). Not
                valid: `errors`, each with its line and column
    - error:    the model failed to answer (`message`)
    - done:     end of stream
    """

    type: Literal[
        "quota", "delta", "retry", "question", "period", "script", "error", "done"
    ]
    remaining: int | None = None
    text: str | None = None
    attempt: int | None = None
    questions: list[StrategyQuestion] | None = None
    start: date | None = None
    end: date | None = None
    script: str | None = None
    valid: bool | None = None
    errors: list[StrategyScriptError] | None = None
    read_back: str | None = None
    fingerprint: str | None = None
    warm_up: str | None = None
    universe: str | None = None
    underlying: str | None = None
    message: str | None = None
