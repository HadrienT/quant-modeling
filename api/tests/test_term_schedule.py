"""A library product's schedule given by explicit dates or by a regular
interval (term_schedule.py, blueprint/wp/36-term-sheet-schedules.md lot 1).

Every equity template splits into a start, an end, its observation schedules
and its written dates. A term sheet that repeats the template's own
frequency renders the template's own script; one that gives dates renders
exactly those dates; one that asks for what the template has not is refused
with a ValueError (a 422 through the API). Priced, a product with its
schedule written out is the same script as the one written by hand."""

from datetime import date, timedelta

import pytest
import quantmodeling as qm
from pydantic import ValidationError

from app import pricing_service, product_templates as pt, term_schedule as ts
from app.schemas import ScriptedProductRequest, ScriptRequest

V = date(2026, 12, 31)
EQUITY = sorted(s for s, t in pt.templates().items() if t.market != "rates")
TYPED = dict(rate=0.03, spot=100.0, vol=0.25, valuation_date=V, model="black_scholes")


def event_dates(script: str):
    """The script's resolved event dates, seen from the day before its start."""
    start = ts.layout(script).start
    events = qm.validate_script(script, (start - timedelta(days=1)).isoformat())
    return [date.fromisoformat(e["date"]) for e in events["events"]]


@pytest.mark.parametrize("slug", EQUITY)
def test_every_template_has_a_start_an_end_and_its_schedules(slug):
    t = pt.get(slug)
    lay = ts.layout(t.script)
    assert lay.start < lay.end
    for _, part in t.parts:  # a part: the script's dates, or fewer (a sure payment)
        p = ts.layout(part)
        assert (p.start, p.end) == (lay.start, lay.end)
        assert len(p.schedules) <= len(lay.schedules) and len(p.written) <= len(
            lay.written
        )


@pytest.mark.parametrize("slug", EQUITY)
def test_an_empty_schedule_and_the_own_frequency_render_the_template(slug):
    """A term sheet that says nothing new changes nothing."""
    plain = pt.render(slug, {}, V, start=V)
    assert pt.render(slug, {}, V, start=V, schedule=pt.Schedule()) == plain
    own = ts.layout(pt.get(slug).script).frequency
    if own is not None:
        same = pt.render(
            slug, {}, V, start=V, schedule=pt.Schedule(observation_frequency=own)
        )
        assert same == plain


def test_a_frequency_sets_the_number_of_observations():
    def count(freq):
        script = pt.render(
            "asian-call",
            {},
            V,
            start=V,
            schedule=pt.Schedule(observation_frequency=freq),
        )
        return len(event_dates(script))

    # start, the schedule's dates (its last one included), the end; the
    # quarterly schedule on its grid, with no stub (it used to observe on
    # 2027-01-31 and 2027-02-28: term_schedule.snap)
    assert count("1M") == 2 + 11
    assert count("3M") == 2 + 4
    weekly = pt.render(
        "asian-call", {}, V, start=V, schedule=pt.Schedule(observation_frequency="1W")
    )
    days = event_dates(weekly)[1:-1]
    # every 7 days, a holiday rolled to the next business day, the last a stub
    assert len(days) > 40 and all(
        1 <= (b - a).days <= 8 for a, b in zip(days, days[1:])
    )


def test_observation_dates_are_written_out_as_given():
    obs = (date(2027, 10, 1), date(2027, 4, 1), date(2027, 7, 1), date(2027, 4, 1))
    end = date(2028, 1, 3)
    script = pt.render(
        "asian-call",
        {},
        V,
        start=V,
        schedule=pt.Schedule(end=end, observation_dates=obs),
    )
    # sorted, a repeat dropped, between the start and the end set to the day
    assert event_dates(script) == [V, *sorted(set(obs)), end]


def test_event_dates_replace_the_written_dates_one_for_one():
    dates = (date(2027, 6, 30), date(2028, 6, 30))
    end = date(2029, 6, 29)
    script = pt.render(
        "athena-autocall",
        {},
        V,
        start=V,
        schedule=pt.Schedule(end=end, event_dates=dates),
    )
    assert event_dates(script) == [V, *dates, end]


def test_an_end_date_is_the_last_date_and_stretches_the_schedule():
    end = date(2028, 12, 29)
    script = pt.render("asian-call", {}, V, start=V, schedule=pt.Schedule(end=end))
    got = event_dates(script)
    assert got[0] == V and got[-1] == end
    # stretched over two years, the schedule keeps its frequency: monthly
    gaps = [(b - a).days for a, b in zip(got[1:-1], got[2:-1])]
    # (a weekend or a holiday rolls a date forward: 24 to 34 days)
    assert len(gaps) >= 19 and all(24 <= g <= 34 for g in gaps)


@pytest.mark.parametrize(
    "slug, schedule, message",
    [
        ("european-call", pt.Schedule(observation_frequency="1M"), "no frequency"),
        (
            "european-call",
            pt.Schedule(observation_dates=(date(2027, 6, 1),)),
            "no observation schedule",
        ),
        (
            "napoleon",
            pt.Schedule(observation_dates=(date(2027, 6, 1),)),
            "2 observation schedules",
        ),
        (
            "athena-autocall",
            pt.Schedule(event_dates=(date(2027, 6, 30),)),
            "event_dates gives 1",
        ),
        (
            "asian-call",
            pt.Schedule(observation_dates=(date(2029, 1, 1),)),
            "not strictly between",
        ),
        ("asian-call", pt.Schedule(observation_dates=(V,)), "not strictly between"),
        ("asian-call", pt.Schedule(observation_frequency="1X"), "not a tenor"),
        (
            "athena-autocall",
            pt.Schedule(event_dates=(date(2028, 6, 30), date(2027, 6, 30))),
            "strictly increasing",
        ),
        ("asian-call", pt.Schedule(end=V), "not after the start"),
        ("interest-rate-swap", pt.Schedule(end=date(2030, 1, 2)), "rates product"),
    ],
)
def test_a_schedule_the_template_cannot_take_is_refused(slug, schedule, message):
    with pytest.raises(ValueError, match=message):
        pt.render(slug, {}, V, start=V, schedule=schedule)


def test_the_request_takes_maturity_or_end_and_frequency_or_dates():
    with pytest.raises(ValidationError, match="`maturity` or `end`"):
        ScriptedProductRequest(
            product="asian-call", maturity=1.0, end=date(2028, 1, 3), **TYPED
        )
    with pytest.raises(ValidationError, match="not both"):
        ScriptedProductRequest(
            product="asian-call",
            observation_frequency="1W",
            observation_dates=[date(2027, 6, 1)],
            **TYPED,
        )
    with pytest.raises(ValidationError):
        ScriptedProductRequest(
            product="asian-call", observation_frequency="weekly", **TYPED
        )


def test_a_term_sheet_with_its_dates_prices_as_the_script_written_by_hand():
    obs = [date(2027, 4, 1), date(2027, 7, 1), date(2027, 10, 1)]
    end = date(2028, 1, 3)
    common = dict(**TYPED, n_paths=20_000, seed=5)
    product = pricing_service.price_scripted_product(
        ScriptedProductRequest(
            product="asian-call", observation_dates=obs, end=end, **common
        )
    )
    by_hand = (
        "2026-12-31\n    strike = 1\n    s0 = spot()\n    acc = 0\n    n = 0\n\n"
        "2027-04-01  2027-07-01  2027-10-01\n    acc = acc + spot()\n    n = n + 1\n\n"
        "2028-01-03\n    acc = acc + spot()\n    n = n + 1\n"
        "    pays max(acc / n - strike * s0, 0)\n"
    )
    script = pricing_service.price_script(
        ScriptRequest(script=by_hand, **common), library=True, start_today=True
    )
    assert product.npv == pytest.approx(script.npv, rel=1e-12)


def test_given_fixings_keep_the_dates_and_fix_the_valuation_date_on_the_spot():
    script = "2027-01-04\n    s0 = spot()\n\n2027-06-01\n    x = 1\n\n2028-01-03\n    pays spot() - s0\n"
    dated = ScriptRequest(script=script, historical_fixings={}, **TYPED)
    kept, fixings = pricing_service._fix_past(dated, script, V, [100.0], True)
    assert kept == script
    assert fixings == {V.isoformat(): [100.0]}
    # a fixing after the valuation date is not one yet
    later = ScriptRequest(
        script=script,
        historical_fixings={date(2026, 12, 1): [90.0], date(2027, 1, 4): [95.0]},
        **TYPED,
    )
    _, fixings = pricing_service._fix_past(later, script, V, [100.0], True)
    assert fixings == {"2026-12-01": [90.0], V.isoformat(): [100.0]}
    # without fixings the whole script moves with its start, as before
    moved, _ = pricing_service._fix_past(
        ScriptRequest(script=script, **TYPED), script, V, [100.0], True
    )
    assert [e.dates[0] for e in ts.events(moved)] == [
        V,
        date(2027, 5, 28),
        date(2027, 12, 30),
    ]


def test_a_sure_part_takes_the_end_and_ignores_the_observations():
    end = date(2028, 6, 30)
    parts = pt.render_parts(
        "shark-fin",
        {},
        V,
        start=V,
        schedule=pt.Schedule(end=end, observation_frequency="1W"),
    )
    sure, knock_out = (s for _, s in parts)
    assert event_dates(sure) == [V, end]
    assert "1W" in knock_out and event_dates(knock_out)[-1] == end


#: one tenor in days, at its shortest
_SHORTEST = {"D": 1, "W": 7, "M": 28, "Y": 365}


@pytest.mark.parametrize("slug", EQUITY)
@pytest.mark.parametrize("maturity", [0.75, 1.5, 2.0, 3.0, 4.25])
def test_a_new_length_leaves_no_stub_in_a_schedule(slug, maturity):
    """A stretched schedule() starts on the grid its last date steps back by
    (term_schedule.snap): no two observations closer than one tenor. Before,
    a three-year worst-of autocall was observed on two consecutive days."""
    try:
        script = pt.render(slug, {}, V, maturity=maturity, start=V)
    except ValueError:
        pytest.skip("a length this product refuses")
    for e in ts.events(script):
        if e.kind != "schedule":
            continue
        line = script.splitlines()[e.line]
        seen = qm.validate_script(
            line + "\n    x = 1\n", (e.dates[0] - timedelta(days=1)).isoformat()
        )["events"]
        ds = [date.fromisoformat(x["date"]) for x in seen]
        gaps = [(b - a).days for a, b in zip(ds, ds[1:])]
        # a business-day roll moves a date by up to four days (a long weekend)
        step = int(e.tenor[:-1]) * _SHORTEST[e.tenor[-1]]
        assert min(gaps) >= step - 4 * (e.tenor[-1] != "D"), (line, gaps)


def test_an_end_date_off_the_months_grid_leaves_no_stub():
    script = pt.render(
        "asian-call",
        {},
        date(2026, 6, 1),
        start=date(2026, 6, 1),
        schedule=pt.Schedule(end=date(2027, 6, 1), observation_frequency="1M"),
    )
    dates = event_dates(script)
    gaps = [(b - a).days for a, b in zip(dates, dates[1:])]
    assert min(gaps) >= 27 and len(dates) == 13
