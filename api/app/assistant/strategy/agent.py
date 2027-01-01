"""The strategy assistant's loop (issue #622): draft -> check -> repair, or ask.

The model answers with either a ```strategy block (a script) or a ```question
block (what it needs to know first). A script goes through three checks, all
deterministic, before the user sees it:

1. the engine's `validate_strategy`, with this page's account (no short
   selling, no borrowing): every syntax, type and domain error with its line
   and column;
2. what this page can run: for a script over assets, a universe it reads and
   no table it does not read yet (`backtest/script.py`, `page_support`); for a
   script over options, a root whose option history is stored
   (`backtest/options.py`, `support`);
3. provenance (quant-backtest ADR-013: a named signal's parameter without
   default is the user's choice, never the assistant's): the universe line,
   the underlying and the half-spread of a script over options, and every call of an operator with such a parameter, quote the user's own
   words for each value in a `# user:` comment, and each quote must be found
   in what the user wrote. A value the model cannot quote is a value it made
   up: the repair message tells it to ask instead.

A rejected script goes back to the model with every error, up to
MAX_ATTEMPTS drafts in all; the last one is then shown with its errors. A
script that passes carries the engine's read-back (`describe_strategy`), which
the user reads and confirms before anything runs.

The period is not in the script (the language has no date): it is two fields
of the page. When the user asks for other dates, the model answers with a
```period block, alone or beside a script, checked like a script
(`check_period`: real days, inside the data, each quoting the user's words)
and sent to the page, which fills its fields with it.
"""

from __future__ import annotations

import json
import re
from dataclasses import dataclass, field
from datetime import date
from functools import lru_cache, partial
from typing import Callable, Iterator, Sequence

import quantbacktest as qb

from ...backtest import options as option_page
from ...backtest import script as page
from ..llm import ChatModel, LLMError, Message
from .prompt import build_system_prompt
from .schemas import BacktestPeriod

#: Drafts in all, the first included: two corrections.
MAX_ATTEMPTS = 3
#: Questions in one reply: what is missing is asked at once, not turn by turn.
MAX_QUESTIONS = 4

_STRATEGY = re.compile(r"```strategy[ \t]*\n(.*?)```", re.DOTALL)
_QUESTION = re.compile(r"```question[ \t]*\n(.*?)```", re.DOTALL)
_PERIOD = re.compile(r"```period[ \t]*\n(.*?)```", re.DOTALL)
_PERIOD_LINE = re.compile(r"^(start|end)\s+(\S+)$")
_QUOTE = re.compile(r'(\w+)\s*=\s*"([^"]*)"')
_USER_COMMENT = re.compile(r"^#\s*user\s*:(.*)$")


@dataclass(frozen=True)
class StrategyCheck:
    ok: bool
    errors: list[dict] = field(default_factory=list)
    read_back: str | None = None
    fingerprint: str | None = None
    warm_up: str | None = None
    universe: str | None = None
    #: The option root of a script over options, which has no universe.
    underlying: str | None = None


Checker = Callable[[str, str], StrategyCheck]


def extract(pattern: re.Pattern, text: str) -> str | None:
    blocks = pattern.findall(text)
    if not blocks:
        return None
    # Last block wins: a reply may quote an old snippet before the answer.
    body = blocks[-1].strip("\n")
    return body if body.strip() else None


def parse_questions(block: str) -> list[dict]:
    """The questions of a block, each with its options: a line of text after
    options starts the next question."""
    found: list[dict] = []
    for line in filter(None, map(str.strip, block.splitlines())):
        if line.startswith("-"):
            if not found:
                found.append({"question": "", "options": []})
            found[-1]["options"].append(line[1:].strip())
        elif found and not found[-1]["options"]:
            found[-1]["question"] += f" {line}"
        else:
            found.append({"question": line, "options": []})
    for q in found:
        q["question"] = q["question"] or "Could you say more?"
    return found[:MAX_QUESTIONS] or [{"question": "Could you say more?", "options": []}]


@lru_cache(maxsize=1)
def paper_parameters() -> dict[str, tuple[str, ...]]:
    """Operator → its parameters without default that the paper chose: what
    the user must say (ADR-013). Read from the engine's registry."""
    out: dict[str, tuple[str, ...]] = {}
    for o in qb.strategy_grammar()["operators"]:
        names = tuple(
            p["name"] for p in o["parameters"] if p.get("required") and p.get("paper")
        )
        if names:
            out[o["name"]] = names
    return out


def _split_comment(line: str) -> tuple[str, str]:
    """Code and comment of a line; a `#` inside a string is not a comment."""
    quoted = False
    for i, ch in enumerate(line):
        if ch == '"' and (i == 0 or line[i - 1] != "\\"):
            quoted = not quoted
        elif ch == "#" and not quoted:
            return line[:i], line[i:]
    return line, ""


def _normal(text: str) -> str:
    text = text.lower()
    for a, b in (("’", "'"), ("‘", "'"), ("–", "-"), ("—", "-")):
        text = text.replace(a, b)
    text = text.replace('"', "").replace("“", "").replace("”", "")
    return " ".join(text.split())


def provenance_errors(script: str, user_text: str) -> list[dict]:
    """The values the user did not give: a missing or unfound `# user:`
    quote on the universe or underlying line, on a fill, or on a call with a
    paper parameter."""
    said = _normal(user_text)
    named = paper_parameters()
    errors: list[dict] = []
    for number, line in enumerate(script.splitlines(), start=1):
        code, comment = _split_comment(line)
        needed: list[tuple[str, str]] = []
        if re.match(r"\s*universe\b", code):
            needed.append(("universe", "universe"))
        if re.match(r"\s*underlying\b", code):
            needed.append(("underlying", "underlying"))
        if re.search(r"\bfill\s*\(", code):
            needed.append(("fill", "half_spread"))
        for op, params in named.items():
            if re.search(rf"\b{op}\s*\(", code):
                needed += [(op, p) for p in params]
        if not needed:
            continue
        match = _USER_COMMENT.match(comment.strip())
        quotes = dict(_QUOTE.findall(match.group(1))) if match else {}
        for op, param in needed:
            what = f"the {op}" if op == param else f"{op}'s {param}"
            quote = quotes.get(param)
            if quote is None:
                errors.append(
                    {
                        "line": number,
                        "column": 1,
                        "message": f'{what} has no `# user: {param}="..."` '
                        "quote of the user's words: if the user did not say "
                        "it, ask with a ```question block instead of choosing",
                    }
                )
            elif not _normal(quote) or _normal(quote) not in said:
                errors.append(
                    {
                        "line": number,
                        "column": 1,
                        "message": f'the quote "{quote}" for {what} is not in '
                        "what the user wrote: quote their exact words, or ask "
                        "with a ```question block if they did not give it",
                    }
                )
    return errors


@dataclass(frozen=True)
class PeriodCheck:
    """`start` and `end`: the days asked for, None when left unchanged."""

    start: date | None = None
    end: date | None = None
    errors: list[str] = field(default_factory=list)


def check_period(block: str, said: str, page: BacktestPeriod | None) -> PeriodCheck:
    """The dates of a ```period block: real days, inside the page's data, in
    order with the date left unchanged, each quoting the user's words."""
    days: dict[str, date] = {}
    errors: list[str] = []
    for line in filter(str.strip, block.splitlines()):
        code, comment = _split_comment(line)
        match = _PERIOD_LINE.match(code.strip())
        if match is None:
            errors.append(f'"{code.strip()}" is not `start YYYY-MM-DD` or `end ...`')
            continue
        name, text = match.groups()
        try:
            days[name] = date.fromisoformat(text)
        except ValueError:
            errors.append(f'"{text}" is not a day written YYYY-MM-DD')
            continue
        user = _USER_COMMENT.match(comment.strip())
        quote = dict(_QUOTE.findall(user.group(1))).get(name) if user else None
        if not quote or not _normal(quote) or _normal(quote) not in _normal(said):
            errors.append(
                f'the {name} date has no `# user: {name}="..."` quote found in '
                "what the user wrote: quote their exact words, leave the line "
                "out if they did not ask for that date, or ask"
            )
        if page is not None and not page.first <= days[name] <= page.last:
            errors.append(
                f"the {name} date {text} is outside the data, which run from "
                f"{page.first} to {page.last}: say so to the user"
            )
    if not days and not errors:
        errors.append("the block names no date")
    start = days.get("start", page.start if page else None)
    end = days.get("end", page.end if page else None)
    if start is not None and end is not None and start >= end:
        errors.append(f"the start {start} is not before the end {end}")
    return PeriodCheck(days.get("start"), days.get("end"), errors)


def _first_line_of(script: str, words: Sequence[str]) -> int:
    for number, line in enumerate(script.splitlines(), start=1):
        code, _ = _split_comment(line)
        if any(re.search(rf"\b{re.escape(w)}\b", code) for w in words):
            return number
    return 1


def _subject(reason: str) -> list[str]:
    """The words of the script a reason of `page_support` is about."""
    if reason.startswith("the universe"):
        return ["universe"]
    if reason.startswith("the underlying"):
        return ["underlying"]
    for joint in (" needs ", " is not a "):
        if joint in reason:
            head = reason.split(joint)[0]
            break
    else:
        head = reason.split()[0]
    return [w.strip("() ") for w in head.split(",")]


def check_strategy(
    script: str,
    user_text: str,
    histories: Sequence[option_page.OptionHistory] | None = None,
) -> StrategyCheck:
    """`histories`: the option roots the page can run on, None when they could
    not be read."""
    checked = page.validate(script)
    if not checked["ok"]:
        return StrategyCheck(False, errors=list(checked["errors"]))
    canonical = json.loads(checked["canonical"])
    underlying = canonical.get("underlying")
    reasons = (
        page.page_support(canonical)
        if underlying is None
        else option_page.support(canonical, histories)
    )
    errors = [
        {
            "line": _first_line_of(script, _subject(reason)),
            "column": 1,
            "message": f"this page cannot run it: {reason}",
        }
        for reason in reasons
    ]
    errors += provenance_errors(script, user_text)
    if errors:
        return StrategyCheck(False, errors=errors)
    return StrategyCheck(
        True,
        # The read-back is the engine's, never the model's.
        read_back=qb.describe_strategy(script),
        fingerprint=checked["fingerprint"],
        warm_up=checked["warm_up"]["text"],
        universe=canonical.get("universe"),
        underlying=underlying,
    )


def _located(errors: Sequence[dict]) -> str:
    return "\n".join(
        f"- line {e['line']}, column {e['column']}: {e['message']}" for e in errors
    )


def _period_repair_message(errors: Sequence[str]) -> Message:
    return {
        "role": "user",
        "content": (
            "The page rejected the ```period block you just wrote:\n\n"
            + "\n".join(f"- {e}" for e in errors)
            + "\n\nAnswer again in full, with the corrected ```period block and, "
            "if you wrote one, the same ```strategy or ```question block. If the "
            "dates cannot be had, leave the ```period block out and explain why."
        ),
    }


def _repair_message(errors: Sequence[dict]) -> Message:
    return {
        "role": "user",
        "content": (
            "The engine rejected the script you just wrote:\n\n"
            f"{_located(errors)}\n\n"
            "Fix every error and answer again with the complete corrected "
            "script in a single ```strategy block, followed by one sentence on "
            "what you changed. Do not change what the user asked for just to "
            "make it pass: if a value is missing, answer with a ```question "
            "block; if the page cannot run what they asked, say why in plain "
            "words, name what it can run that is nearest, and stop there."
        ),
    }


def run_strategy_assistant(
    *,
    model: ChatModel,
    history: Sequence[Message],
    current_script: str | None,
    checker: Checker | None = None,
    period: BacktestPeriod | None = None,
    histories: Sequence[option_page.OptionHistory] | None = None,
) -> Iterator[dict]:
    """Yield wire events (see schemas.py): delta / retry / question / period /
    script / error / done."""
    checker = checker or partial(check_strategy, histories=histories)
    system = build_system_prompt(
        current_script=current_script, period=period, histories=histories
    )
    # What the user wrote, the script they hold included: where a quote of
    # theirs may come from.
    said = "\n".join(m["content"] for m in history if m["role"] == "user")
    user_text = f"{said}\n{current_script or ''}"
    messages: list[Message] = list(history)
    try:
        for attempt in range(1, MAX_ATTEMPTS + 1):
            reply = ""
            for delta in model.stream(system, messages):
                reply += delta
                yield {"type": "delta", "text": delta}

            block = extract(_PERIOD, reply)
            if block is not None:
                asked = check_period(block, said, period)
                if not asked.errors:
                    yield {
                        "type": "period",
                        "start": asked.start and asked.start.isoformat(),
                        "end": asked.end and asked.end.isoformat(),
                    }
                elif attempt < MAX_ATTEMPTS:
                    yield {
                        "type": "retry",
                        "attempt": attempt,
                        "errors": [
                            {"line": 1, "column": 1, "message": e} for e in asked.errors
                        ],
                    }
                    messages += [
                        {"role": "assistant", "content": reply},
                        _period_repair_message(asked.errors),
                    ]
                    continue
                else:
                    yield {
                        "type": "error",
                        "message": "The period was not changed: set it in the "
                        "Start and End fields.",
                    }

            question = extract(_QUESTION, reply)
            if question is not None:
                yield {"type": "question", "questions": parse_questions(question)}
                break
            script = extract(_STRATEGY, reply)
            if script is None:
                break  # an explanation: nothing to check

            result = checker(script, user_text)
            if result.ok:
                yield {
                    "type": "script",
                    "script": script,
                    "valid": True,
                    "errors": [],
                    "read_back": result.read_back,
                    "fingerprint": result.fingerprint,
                    "warm_up": result.warm_up,
                    "universe": result.universe,
                    "underlying": result.underlying,
                }
                break
            if attempt == MAX_ATTEMPTS:
                # Give up honestly: the last draft, with its errors.
                yield {
                    "type": "script",
                    "script": script,
                    "valid": False,
                    "errors": result.errors,
                    "read_back": None,
                    "fingerprint": None,
                    "warm_up": None,
                    "universe": None,
                    "underlying": None,
                }
                break
            yield {"type": "retry", "attempt": attempt, "errors": result.errors}
            messages += [
                {"role": "assistant", "content": reply},
                _repair_message(result.errors),
            ]
    except LLMError as exc:
        yield {"type": "error", "message": str(exc)}
    yield {"type": "done"}
