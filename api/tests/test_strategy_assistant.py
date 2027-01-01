"""The strategy assistant of the backtest page (issue #622): the real engine
(`validate_strategy`, `describe_strategy`) and a fake model. The Anthropic
API is never called."""

from __future__ import annotations

import json

import pytest
import quantbacktest as qb
from fastapi import HTTPException
from fastapi.testclient import TestClient

from api.app.assistant import quota
from api.app.assistant.llm import LLMError
from api.app.assistant.strategy import agent
from api.app.assistant.strategy.agent import (
    MAX_ATTEMPTS,
    check_strategy,
    provenance_errors,
    run_strategy_assistant,
)
from api.app.assistant.advice import NO_ADVICE
from api.app.assistant.strategy.prompt import EXAMPLES, build_system_prompt
from api.app.assistant.strategy.schemas import BacktestPeriod, StrategyChatEvent
from api.app.backtest.options import OptionHistory
from api.app.audit.sinks import (
    InMemorySink,
    reset_sink_for_testing,
    set_sink_for_testing,
)
from api.app.main import app
from api.app.routers import assistant as route
from api.tests.test_assistant import FakeModel, _drain, types

SENTENCE = (
    "Buy the 10% of S&P 500 members with the best 12-month return, skipping "
    "the last month, rebalanced monthly."
)
GOOD = (
    'strategy "Momentum 12-1"\n'
    'universe sp500_members  # user: universe="S&P 500 members"\n'
    "schedule rebalance monthly\n"
    "signal mom = momentum(lookback=12m, skip=1m)"
    '  # user: lookback="12-month return", skip="skipping the last month"\n'
    "portfolio long_short(mom, long=top 10%)\n"
)
#: A typo the engine locates: `montly` is not a calendar.
BAD = GOOD.replace("rebalance monthly", "rebalance montly")


HISTORIES = [
    OptionHistory(
        root=root,
        first="2023-06-01",
        last="2026-12-30",
        sources=[dict(source="thetadata", first="2023-06-01", last="2026-12-30")],
        european=european,
        max_years=years,
    )
    for root, european, years in (
        ("SPX", True, 2),
        ("SPY", False, 2),
        ("MSFT", False, 5),
    )
]


def fenced(script: str) -> str:
    return f"Here it is:\n```strategy\n{script}```\nI kept the defaults."


def run(model, sentence=SENTENCE, current_script=None):
    return list(
        run_strategy_assistant(
            model=model,
            history=[{"role": "user", "content": sentence}],
            current_script=current_script,
        )
    )


# --- the prompt must not teach the model a dead idiom -------------------------


@pytest.mark.parametrize("sentence", list(EXAMPLES))
def test_every_prompt_example_is_valid_runnable_and_quotes_its_sentence(sentence):
    result = check_strategy(EXAMPLES[sentence], sentence, HISTORIES)
    assert result.ok, result.errors
    assert result.read_back == qb.describe_strategy(EXAMPLES[sentence])


def test_the_prompt_s_catalogue_is_the_engine_s():
    prompt = build_system_prompt(current_script=None)
    grammar = qb.strategy_grammar()
    assert grammar["ebnf"].strip() in prompt
    for o in grammar["operators"]:
        assert (f"- {o['name']}(" in prompt) == bool(o["available"]), o["name"]
    # A paper's choice is offered, never presented as a default.
    assert "skip: days/months (required, the paper: " in prompt


def test_the_prompt_carries_the_user_s_current_script():
    assert GOOD.strip() in build_system_prompt(current_script=GOOD)


def test_the_prompt_refuses_personal_investment_advice_but_not_a_rule():
    """What the model is told, not what it answers: that needs the API."""
    assert NO_ADVICE in build_system_prompt(current_script=None)
    assert "A rule or a payoff the user states is not a request" in NO_ADVICE


# --- the checks -------------------------------------------------------------


def test_a_valid_script_is_read_back_by_the_engine():
    result = check_strategy(GOOD, SENTENCE)
    assert result.ok
    assert result.read_back == qb.describe_strategy(GOOD)
    assert result.fingerprint == qb.validate_strategy(GOOD)["fingerprint"]
    assert result.universe == "sp500_members"


def test_the_engine_s_errors_come_with_their_positions():
    result = check_strategy(BAD, SENTENCE)
    assert not result.ok
    assert result.errors[0]["line"] == 3 and result.errors[0]["column"] > 1


def test_a_paper_parameter_the_user_did_not_give_is_refused():
    """ADR-013: momentum's skip has no default. A model that writes the
    paper's month when the user said nothing about it has defaulted it."""
    sentence = "Buy the top decile of S&P 500 members by 12-month momentum."
    script = GOOD.replace('"12-month return"', '"12-month momentum"').replace(
        'skip="skipping the last month"', 'skip="the last month"'
    )
    errors = provenance_errors(script, sentence)
    assert [e["line"] for e in errors] == [4]
    assert "momentum's skip" in errors[0]["message"]
    assert "question" in errors[0]["message"]


def test_a_value_without_a_quote_and_a_universe_without_one_are_refused():
    script = GOOD.replace('  # user: universe="S&P 500 members"', "").replace(
        ', skip="skipping the last month"', ""
    )
    errors = provenance_errors(script, SENTENCE)
    assert {(e["line"], "universe" in e["message"]) for e in errors} == {
        (2, True),
        (4, False),
    }


def test_a_quote_may_come_from_the_script_the_user_holds():
    follow_up = "Make it quarterly."
    assert provenance_errors(GOOD, follow_up + "\n" + GOOD) == []


def test_a_quote_ignores_case_and_spacing():
    assert provenance_errors(GOOD, SENTENCE.upper().replace(" ", "  ")) == []


def test_a_group_the_page_does_not_hold_is_an_error_at_its_line():
    """Issue #734: sectors are read (`sector`, `gics`, `ff12`, `ff49`); another
    group name is refused at the line that names it."""
    script = (
        'strategy "Value within sectors"\n'
        'universe all  # user: universe="my stocks"\n'
        "schedule rebalance monthly\n"
        'signal bm = value(price_lag=0d)  # user: price_lag="today"\n'
        "score s = rank(bm) within sector\n"
        "portfolio long_short(s, long=top 10%)\n"
    )
    said = "Value within sectors on my stocks, priced today"
    assert check_strategy(script, said).ok
    result = check_strategy(script.replace("within sector", "within industry"), said)
    assert not result.ok
    (error,) = result.errors
    assert error["line"] == 5 and "not a group this page reads" in error["message"]


def test_fundamentals_and_factors_are_read_and_an_unknown_name_is_located():
    """Issue #734: the page hands the engine factors and fundamentals; a name
    it does not hold is refused at the line that names it."""
    value = (
        'strategy "Value"\n'
        'universe all  # user: universe="my stocks"\n'
        "schedule rebalance monthly\n"
        'signal bm = value(price_lag=0d)  # user: price_lag="today"\n'
        "portfolio long_short(bm, long=top 10%)\n"
    )
    assert check_strategy(value, "Value on my stocks, priced today").ok
    unknown = (
        'strategy "Low beta"\n'
        'universe all  # user: universe="my stocks"\n'
        "schedule rebalance monthly\n"
        'signal b = beta(to=factor("vix"), window=252d)\n'
        "portfolio long_short(b, long=bottom 10%)\n"
    )
    result = check_strategy(unknown, "Low beta on my stocks")
    (error,) = result.errors
    assert error["line"] == 4 and "not a factor this page reads" in error["message"]


def test_the_prompt_s_page_paragraph_is_what_page_support_checks():
    """The list of what the page refuses is written from `script.NEEDS`, and
    names every factor, fundamental and group the page reads:
    the prompt cannot promise a table the run refuses, nor hide one it reads."""
    from api.app.backtest import market as mkt
    from api.app.backtest import script as page

    prompt = build_system_prompt(current_script=None)
    paragraph = prompt[prompt.index("- What this page runs") :]
    refused = paragraph[paragraph.index("It does NOT read") :]
    for operator, table in page.NEEDS.items():
        assert f"{table} (" in refused and f"{operator}()" in refused, operator
    readable = paragraph[: paragraph.index("It does NOT read")]
    for name in (*mkt.SCRIPT_FACTORS, *mkt.SCRIPT_FUNDAMENTALS, *mkt.SCRIPT_GROUPS):
        assert name in readable, name
    for operator in (
        "factor",
        "value",
        "profitability",
        "low_idiosyncratic_volatility",
    ):
        assert operator not in page.NEEDS


# --- the loop ---------------------------------------------------------------


def test_happy_path_streams_then_offers_the_script_with_its_read_back():
    model = FakeModel(fenced(GOOD))
    events = run(model)
    assert types(events)[-2:] == ["script", "done"]
    script = events[-2]
    assert script["valid"] and script["errors"] == []
    assert script["script"] == GOOD.rstrip("\n")
    assert script["read_back"] == qb.describe_strategy(GOOD)
    assert script["universe"] == "sp500_members"
    assert "".join(e["text"] for e in events if e["type"] == "delta") == fenced(GOOD)
    assert len(model.calls) == 1


def test_a_rejected_draft_is_retried_with_its_located_errors():
    model = FakeModel(fenced(BAD), fenced(GOOD))
    events = run(model)
    retry = next(e for e in events if e["type"] == "retry")
    assert retry["attempt"] == 1 and retry["errors"][0]["line"] == 3
    assert events[-2]["type"] == "script" and events[-2]["valid"]
    repair = model.calls[1][-1]
    assert repair["role"] == "user" and "line 3, column" in repair["content"]
    assert model.calls[1][-2] == {"role": "assistant", "content": fenced(BAD)}


def test_retries_are_bounded_and_the_last_draft_is_shown_with_its_errors():
    model = FakeModel(*[fenced(BAD)] * MAX_ATTEMPTS)
    events = run(model)
    assert types(events).count("retry") == MAX_ATTEMPTS - 1
    last = events[-2]
    assert last["type"] == "script" and not last["valid"]
    assert last["errors"][0]["line"] == 3 and last["read_back"] is None
    assert len(model.calls) == MAX_ATTEMPTS


def test_an_ambiguous_sentence_gets_a_question_not_a_script():
    reply = (
        "```question\nWhich universe?\n- The S&P 500 members of each day\n"
        "- Tickers you choose\n```"
    )
    checked: list[str] = []

    def checker(script, user_text):
        checked.append(script)
        return check_strategy(script, user_text)

    events = list(
        run_strategy_assistant(
            model=FakeModel(reply),
            history=[{"role": "user", "content": "Buy momentum stocks"}],
            current_script=None,
            checker=checker,
        )
    )
    asked = next(e for e in events if e["type"] == "question")
    assert asked["questions"] == [
        {
            "question": "Which universe?",
            "options": ["The S&P 500 members of each day", "Tickers you choose"],
        }
    ]
    assert "script" not in types(events) and checked == []


def test_a_draft_that_defaults_a_paper_value_is_sent_back_to_ask():
    sentence = "Buy the top decile of S&P 500 members by momentum, monthly."
    question = "```question\nWhich formation period and skip?\n- 12-1\n```"
    model = FakeModel(fenced(GOOD), question)
    events = run(model, sentence=sentence)
    assert types(events).count("retry") == 1
    assert "ask with a ```question block" in model.calls[1][-1]["content"]
    (asked,) = next(e for e in events if e["type"] == "question")["questions"]
    assert asked["options"] == ["12-1"]


def test_model_failure_is_reported_and_the_stream_still_ends():
    events = run(FakeModel(LLMError("The model provider is unavailable.")))
    assert types(events) == ["error", "done"]


def test_every_event_fits_the_documented_wire_schema():
    reply = "```question\nWhich one?\n- a\n```"
    events = run(FakeModel(fenced(BAD), fenced(GOOD))) + run(FakeModel(reply))
    for e in events:
        StrategyChatEvent.model_validate(e)


# --- options ----------------------------------------------------------------

#: The conversation of a user who could not run a covered call on MSFT, in
#: short: what they said over several turns, and the script it makes.
SAID = (
    "I want to own MSFT and sell a call on it each month, one at a time.\n"
    "ATM + 1%\n1. 100% of my shares\n2. halfway between the mid and the bid"
)
COVERED_CALL = (
    'strategy "MSFT covered call"\n'
    'underlying MSFT  # user: underlying="MSFT"\n'
    "schedule roll at_expiry\n"
    "options short call(expiry=nearest, days=30, strike=moneyness, value=101%)\n"
    "size covered(100%)\n"
    "costs fill(half_spread=50%)"
    '  # user: half_spread="halfway between the mid and the bid"\n'
)


def ask_options(model, sentence=SAID, histories=HISTORIES, history=None):
    return list(
        run_strategy_assistant(
            model=model,
            history=history or [{"role": "user", "content": sentence}],
            current_script=None,
            histories=histories,
        )
    )


def test_a_script_over_options_is_offered_with_its_root_and_no_universe():
    events = ask_options(FakeModel(fenced(COVERED_CALL)))
    script = events[-2]
    assert script["type"] == "script" and script["valid"], script["errors"]
    assert script["underlying"] == "MSFT" and script["universe"] is None
    assert 'the root "MSFT"' in script["read_back"]
    StrategyChatEvent.model_validate(script)


def test_an_option_root_not_stored_is_said_and_never_asks_for_a_universe():
    """The page used to answer `the universe "None" is not one this page reads`."""
    result = check_strategy(COVERED_CALL, SAID, HISTORIES[:2])
    (error,) = result.errors
    assert error["line"] == 2
    assert "MSFT has no option history here" in error["message"]
    assert "SPX, SPY" in error["message"]
    assert "universe" not in error["message"]


def test_the_half_spread_is_the_user_s_choice():
    script = COVERED_CALL.replace(
        '  # user: half_spread="halfway between the mid and the bid"', ""
    )
    (error,) = check_strategy(script, SAID, HISTORIES).errors
    assert error["line"] == 6 and "fill's half_spread" in error["message"]


def test_everything_missing_is_asked_at_once():
    reply = (
        "```question\nWhich strike?\n- At the money\n- 1% above the price\n"
        "At which price does each sale go through?\n- The middle\n- The bid\n```"
    )
    events = ask_options(FakeModel(reply), "A covered call on MSFT")
    asked = next(e for e in events if e["type"] == "question")["questions"]
    assert [q["question"] for q in asked] == [
        "Which strike?",
        "At which price does each sale go through?",
    ]
    assert asked[1]["options"] == ["The middle", "The bid"]
    block = "\n".join(f"Question {k}?\n- a" for k in range(6))
    assert len(agent.parse_questions(block)) == agent.MAX_QUESTIONS
    assert agent.parse_questions("A question\non two lines")[0] == {
        "question": "A question on two lines",
        "options": [],
    }


def test_a_summary_is_answered_in_text_from_what_the_page_refused():
    """The page's refusal is in the conversation the client sends."""
    history = [
        {"role": "user", "content": SAID},
        {
            "role": "assistant",
            "content": fenced(COVERED_CALL)
            + "\n[The page refused this draft]\nline 2, column 1: no history",
        },
        {"role": "user", "content": "Write a summary of what we chose and the issue"},
    ]
    summary = "You hold MSFT.\n```text\n" + COVERED_CALL + "```\nRefused: no history"
    model = FakeModel(summary)
    events = ask_options(model, history=history)
    assert set(types(events)) == {"delta", "done"}
    assert "[The page refused this draft]" in model.calls[0][1]["content"]


def test_the_prompt_says_which_options_are_stored_and_what_it_must_not_do():
    prompt = build_system_prompt(current_script=None, histories=HISTORIES)
    assert "* MSFT: 2023-06-01 to 2026-12-30; stock or ETF, covered calls" in prompt
    assert "[The page refused this draft]" in prompt
    assert "ASK EVERYTHING" in prompt and "one thing at a time" not in prompt
    assert "NOT a\n    percentage of the option's price" in prompt
    unread = build_system_prompt(current_script=None, histories=None)
    assert "cannot be read at the moment" in unread and "* MSFT:" not in unread


# --- the period -------------------------------------------------------------

PAGE = BacktestPeriod(
    start="2008-01-02", end="2026-12-15", first="1993-01-29", last="2026-12-15"
)
SINCE_2020 = '```period\nstart 2020-01-01  # user: start="since 2020"\n```'


def ask_period(model, sentence, period=PAGE):
    return list(
        run_strategy_assistant(
            model=model,
            history=[{"role": "user", "content": sentence}],
            current_script=GOOD,
            period=period,
        )
    )


def test_the_prompt_tells_the_page_s_period_and_that_it_can_be_chosen():
    prompt = build_system_prompt(current_script=None, period=PAGE)
    assert "start 2008-01-02, end 2026-12-15" in prompt
    assert "from 1993-01-29 to 2026-12-15" in prompt
    assert "Never say that the period cannot be" in prompt


def test_a_period_alone_is_sent_to_the_page_without_a_script():
    events = ask_period(FakeModel(SINCE_2020), "Show me since 2020")
    assert set(types(events)[:-2]) == {"delta"}
    assert types(events)[-2:] == ["period", "done"]
    assert (events[-2]["start"], events[-2]["end"]) == ("2020-01-01", None)
    for e in events:
        StrategyChatEvent.model_validate(e)


@pytest.mark.parametrize("other", ["script", "question"])
def test_a_period_comes_with_the_script_or_the_question_of_its_reply(other):
    block = fenced(GOOD) if other == "script" else "```question\nWhich?\n- a\n```"
    events = ask_period(
        FakeModel(f"{SINCE_2020}\n{block}"), f"{SENTENCE} Only since 2020."
    )
    assert types(events)[-3:] == ["period", other, "done"]


@pytest.mark.parametrize(
    "block, reason",
    [
        ("start 2020-01-01", "has no `# user: start"),
        ('start 2020-01-01  # user: start="since 2021"', "has no `# user: start"),
        ('start 2020-02-30  # user: start="since 2020"', "not a day"),
        ('start 1980-01-01  # user: start="since 2020"', "outside the data"),
        ('end 2007-12-31  # user: end="since 2020"', "is not before the end"),
        ("from 2020", "is not `start"),
        ("# nothing", "is not `start"),
    ],
)
def test_a_period_the_page_cannot_hold_is_refused(block, reason):
    check = agent.check_period(block, "Show me since 2020", PAGE)
    assert any(reason in e for e in check.errors), check.errors


def test_a_refused_period_is_retried_then_given_up_without_losing_the_script():
    bad = "```period\nstart 2020-01-01\n```"
    model = FakeModel(bad, SINCE_2020)
    events = ask_period(model, "Show me since 2020")
    assert [t for t in types(events) if t != "delta"] == ["retry", "period", "done"]
    assert "```period" in model.calls[1][-1]["content"]

    events = ask_period(FakeModel(*[f"{bad}\n{fenced(GOOD)}"] * MAX_ATTEMPTS), SENTENCE)
    assert "period" not in types(events)
    assert types(events)[-3:] == ["error", "script", "done"] and events[-2]["valid"]


# --- the route --------------------------------------------------------------


@pytest.fixture
def anonymous(monkeypatch):
    monkeypatch.setattr(route.ClaudeClient, "from_env", lambda: FakeModel(fenced(GOOD)))
    allowance = quota.AnonymousQuota(per_visitor=2, total=100)
    monkeypatch.setattr(route, "_anonymous_quota", allowance)
    return allowance


@pytest.fixture
def sink():
    memory = InMemorySink()
    set_sink_for_testing(memory)
    yield memory
    reset_sink_for_testing()


def _ask(user=None):
    from api.app.assistant.strategy.schemas import StrategyChatRequest

    req = StrategyChatRequest(messages=[{"role": "user", "content": SENTENCE}])
    return route.strategy_chat_endpoint(req, user=user)


def test_route_streams_the_checked_script_and_records_metadata_only(anonymous, sink):
    events = _drain(_ask(user="alice"))
    assert types(events)[-2:] == ["script", "done"] and events[-2]["valid"]
    (chat,) = [e for e in sink.events if e.type == "assistant.chat"]
    payload = chat.payload
    assert payload["assistant"] == "strategy"
    assert payload["scripts_valid"] == 1
    assert SENTENCE not in json.dumps(payload)


def test_visitors_share_one_daily_allowance_across_both_assistants(anonymous):
    client = TestClient(app)
    body = {"messages": [{"role": "user", "content": SENTENCE}]}
    assert client.post("/api/assistant/scripting/chat", json=body).status_code == 200
    r = client.post("/api/assistant/strategy/chat", json=body)
    assert r.status_code == 200
    assert json.loads(r.text.split("\n\n")[0][len("data: ") :]) == {
        "type": "quota",
        "remaining": 0,
    }
    r = client.post("/api/assistant/strategy/chat", json=body)
    assert r.status_code == 429
    assert r.json()["code"] == route.ANONYMOUS_QUOTA_CODE
    # A signed-in user is not counted.
    assert types(_drain(_ask(user="alice")))[0] != "quota"


def test_route_answers_429_when_every_slot_is_busy():
    taken = 0
    try:
        while route._slots.acquire(blocking=False):
            taken += 1
        with pytest.raises(HTTPException) as exc:
            _ask(user="alice")
        assert exc.value.status_code == 429
    finally:
        for _ in range(taken):
            route._slots.release()


def test_the_request_must_end_with_a_user_message():
    r = TestClient(app).post(
        "/api/assistant/strategy/chat",
        json={"messages": [{"role": "assistant", "content": "hi"}]},
    )
    assert r.status_code == 422


def test_no_test_reaches_the_anthropic_api(monkeypatch):
    """The loop only knows the ChatModel protocol: a fake one is enough, and
    the agent module imports no client of its own."""
    assert not hasattr(agent, "anthropic")
