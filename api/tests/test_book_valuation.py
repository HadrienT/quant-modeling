"""value_book, the wheel's entry point for quant-trading (#566,
docs/book_valuation.md): plain data in, marks, greeks, grid, scenarios and a
replay record out.

Properties: the grid at zero shock is the mark; delta is the grid's finite
difference; put-call parity on European legs; an American call is worth more
than the European when a dividend is due; decimals as strings and as floats
give the same numbers; bit-for-bit determinism across thread counts and in
replay; incomplete data is refused.
"""

import copy

import pytest
import quantmodeling as qm


def book(threads=1):
    return {
        "as_of": "2026-12-14T15:00:00Z",
        "underlyings": {"SPX": "6000", "XYZ": "100"},
        "market": {
            "rate": "0.04",
            "underlyings": {
                "SPX": {"dividend_yield": "0.013", "vol": "0.18"},
                "XYZ": {
                    "rate_curve": {
                        "dates": ["2027-03-19", "2027-12-17"],
                        "zero_rates": ["0.043", "0.041"],
                    },
                    "dividends": [
                        {"ex_date": "2027-02-10", "amount": "0.80"},
                        {"ex_date": "2027-05-12", "amount": "0.80"},
                    ],
                    "vol": "0.27",
                },
            },
        },
        "positions": [
            {
                "key": "spx_c",
                "underlying": "SPX",
                "right": "C",
                "strike": "6100",
                "expiry": "2027-01-15",
                "exercise_style": "european",
                "settlement_type": "cash",
                "settlement_time": "AM",
                "multiplier": "100",
                "quantity": -2,
                "mark": "60.25",
            },
            {
                "key": "spx_p",
                "underlying": "SPX",
                "right": "P",
                "strike": "6100",
                "expiry": "2027-01-15",
                "exercise_style": "european",
                "settlement_time": "AM",
                "multiplier": "100",
                "quantity": 3,
            },
            {
                "key": "xyz_c",
                "underlying": "XYZ",
                "right": "C",
                "strike": "95",
                "expiry": "2027-06-18",
                "exercise_style": "american",
                "settlement_type": "physical",
                "multiplier": "100",
                "quantity": -10,
            },
            {
                "key": "es",
                "underlying": "SPX",
                "instrument": "future",
                "expiry": "2027-03-19",
                "settlement_time": "AM",
                "multiplier": "50",
                "quantity": 1,
            },
        ],
        "grid": {"spot_shocks": [-0.01, 0, 0.01], "vol_shocks": [-0.02, 0, 0.02]},
        "scenarios": [
            {"name": "1987", "spot_shock": "-0.2", "vol_shock": "0.25"},
            {"name": "xyz_up", "spot_shock": "0", "spot_shocks": {"XYZ": "0.05"}},
        ],
        "threads": threads,
        "pde": {"space_steps": 400, "time_steps": 200},
    }


def test_every_position_and_scenario_is_answered_and_finite():
    ans = qm.value_book(book())
    assert set(ans["positions"]) == {"spx_c", "spx_p", "xyz_c", "es"}
    assert set(ans["scenarios"]) == {"1987", "xyz_up"}
    for p in ans["positions"].values():
        for k in ("price", "implied_vol", "delta", "gamma", "vega", "theta"):
            assert p[k] == p[k] and abs(p[k]) < 1e12, k
    assert ans["positions"]["spx_c"]["vol_source"] == "mark"
    assert ans["positions"]["spx_c"]["price"] == pytest.approx(60.25, rel=1e-12)
    assert ans["positions"]["xyz_c"]["method"] == "pde_cash_dividends"
    assert ans["positions"]["es"]["method"] == "forward"
    assert ans["build_info"]["build_sha"] == qm.build_sha()


def test_grid_at_zero_shock_is_the_mark_and_delta_its_difference():
    ans = qm.value_book(book())
    for key, p in ans["positions"].items():
        g = p["grid_prices"]
        assert g[1][1] == p["price"], key
        assert p["grid_pnl"][1][1] == 0.0
        S = 6000.0 if p["underlying"] == "SPX" else 100.0
        fd = (g[2][1] - g[0][1]) / (0.02 * S)
        # a 1 % step: the difference's h^2 truncation (gamma's slope)
        assert p["delta"] == pytest.approx(fd, abs=2e-3), key
    assert ans["grid"]["pnl"][1][1] == 0.0


def test_put_call_parity_on_the_european_legs():
    req = book()
    req["positions"][1]["vol"] = req["positions"][0]["vol"] = "0.2"
    del req["positions"][0]["mark"]
    ans = qm.value_book(req)
    c, p = ans["positions"]["spx_c"], ans["positions"]["spx_p"]
    import math

    df = math.exp(-c["rate"] * c["time_to_expiry"])
    assert c["price"] - p["price"] == pytest.approx(
        df * (c["forward"] - 6100), abs=1e-8
    )


def test_an_american_call_is_worth_its_early_exercise_before_the_ex_date():
    req = book()
    eu = copy.deepcopy(req)
    eu["positions"][2]["exercise_style"] = "european"
    am_price = qm.value_book(req)["positions"]["xyz_c"]["price"]
    eu_price = qm.value_book(eu)["positions"]["xyz_c"]["price"]
    assert am_price > eu_price


def test_dollar_conventions_and_sums():
    ans = qm.value_book(book())
    p = ans["positions"]["xyz_c"]
    d = p["dollars"]
    assert d["delta_shares"] == pytest.approx(p["delta"] * -1000, rel=1e-15)
    assert d["delta_dollars"] == pytest.approx(p["delta"] * -1000 * 100, rel=1e-15)
    assert d["vega_dollars"] == pytest.approx(p["vega"] * -1000, rel=1e-15)
    assert d["theta_dollars"] == pytest.approx(p["theta"] * -1000, rel=1e-15)
    spx = sum(
        q["dollars"]["vega_dollars"]
        for q in ans["positions"].values()
        if q["underlying"] == "SPX"
    )
    assert ans["underlyings"]["SPX"]["vega_dollars"] == pytest.approx(spx, rel=1e-14)
    total = sum(u["scenarios"]["1987"] for u in ans["underlyings"].values())
    assert ans["scenarios"]["1987"] == pytest.approx(total, rel=1e-14)
    # xyz_up moves XYZ only
    assert ans["underlyings"]["SPX"]["scenarios"]["xyz_up"] == 0.0


def test_strings_and_floats_give_the_same_numbers():
    req = book()
    floats = copy.deepcopy(req)
    floats["underlyings"] = {"SPX": 6000.0, "XYZ": 100.0}
    floats["positions"][0]["strike"] = 6100.0
    a, b = qm.value_book(req), qm.value_book(floats)
    assert a["positions"] == b["positions"]


def test_same_numbers_whatever_the_threads_and_in_replay():
    one, many = qm.value_book(book(1)), qm.value_book(book(6))
    assert one["positions"] == many["positions"]
    assert one["scenarios"] == many["scenarios"]
    assert one["grid"] == many["grid"]
    # threads is not part of the replay identity
    assert one["replay"]["digest"] == many["replay"]["digest"]
    again = qm.replay_book(one["replay"])
    assert again["replay_check"] == {"digest_matches": True, "same_build": True}
    assert again["positions"] == one["positions"]
    assert again["scenarios"] == one["scenarios"]


@pytest.mark.parametrize(
    "breaks",
    [
        lambda r: r["underlyings"].pop("XYZ"),  # no spot for a position
        lambda r: r["market"]["underlyings"]["SPX"].pop("vol"),  # no vol, no mark
        lambda r: r["positions"][0].update(mark="0"),  # no vol reprices it
        lambda r: r["positions"][1].update(mark="1"),  # below the put's intrinsic value
        lambda r: r["positions"][0].update(expiry="2026-12-01"),  # expired
        lambda r: r["positions"][0].update(strike="6,100"),  # not a decimal
        lambda r: r["positions"][0].update(right="CALL"),
        lambda r: r.update(as_of="2026-12-14 15:00"),  # no offset
    ],
)
def test_incomplete_or_wrong_data_is_refused(breaks):
    req = book()
    breaks(req)
    with pytest.raises((ValueError, RuntimeError)):
        qm.value_book(req)


def strict_book():
    """book() with every field strict mode requires (#658)."""
    req = book()
    req["strict"] = True
    req["market"]["underlyings"]["XYZ"]["dividend_yield"] = "0"
    req["positions"][2]["settlement_time"] = "PM"
    req["grid"] = {"spot_shocks": [-0.1, 0, 0.1], "vol_shocks": [0, 0.05]}
    return req


def test_strict_mode_with_every_field_gives_the_lenient_numbers():
    strict = qm.value_book(strict_book())
    lenient_req = strict_book()
    del lenient_req["strict"]
    lenient = qm.value_book(lenient_req)
    assert strict["positions"] == lenient["positions"]
    assert strict["replay"]["digest"] == lenient["replay"]["digest"]


@pytest.mark.parametrize(
    "breaks, field",
    [
        (lambda r: r["market"].pop("rate"), "underlying SPX rate"),
        (
            lambda r: r["market"]["underlyings"]["SPX"].pop("dividend_yield"),
            "underlying SPX dividend_yield",
        ),
        (lambda r: r["positions"][0].pop("settlement_time"), "spx_c settlement_time"),
        (lambda r: r["positions"][0].pop("exercise_style"), "spx_c exercise_style"),
        (lambda r: r["positions"][0].pop("multiplier"), "spx_c multiplier"),
        (lambda r: r["positions"][3].pop("multiplier"), "es multiplier"),
        (lambda r: r.pop("grid"), "grid"),
        (lambda r: r["grid"].pop("spot_shocks"), "grid spot_shocks"),
        (lambda r: r["grid"].pop("vol_shocks"), "grid vol_shocks"),
    ],
)
def test_strict_mode_refuses_each_omitted_field_by_name(breaks, field):
    req = strict_book()
    breaks(req)
    with pytest.raises(ValueError, match=field):
        qm.value_book(req)
    del req["strict"]  # the lenient default still answers
    qm.value_book(req)


def test_strict_flag_must_be_a_boolean():
    req = strict_book()
    req["strict"] = "yes"
    with pytest.raises(ValueError, match="strict"):
        qm.value_book(req)


def test_the_answer_echoes_the_market_inputs_used():
    out = qm.value_book(book())
    spx = out["underlyings"]["SPX"]["market_used"]
    assert spx == {"rate": 0.04, "dividend_yield": 0.013, "dividend_count": 0}
    xyz = out["underlyings"]["XYZ"]["market_used"]
    assert xyz["dividend_yield"] == 0.0 and xyz["dividend_count"] == 2
    assert xyz["rate_curve"]["zero_rates"] == [0.043, 0.041]
    assert len(xyz["rate_curve"]["times"]) == 2
