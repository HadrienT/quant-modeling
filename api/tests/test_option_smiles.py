"""The options on a share of a netting set, each on the smile of its expiry
(blueprint/wp/23-xva.md, "The smile between the options on a share", #173)."""

from __future__ import annotations

import math

import pytest
import quantmodeling as qm

from api.app import portfolio_models, vol_smile, xva_record
from api.app.xva_schemas import XvaRequest, XvaResponse
from api.tests.test_portfolio_xva import (  # noqa: F401 — fixtures
    AS_OF,
    _forward,
    _option,
    _pf,
    euro_history,
    ledger,
    risks,
    shares,
)
from api.tests.test_portfolio_xva_shares import _book, _pf_of
from api.tests.test_volatility_term_structure import (  # noqa: F401 — fixture
    ON,
    black,
    smile,
    smiles,
)
from api.tests.test_xva import store  # noqa: F401 — fixture


def values(body: dict) -> list[float]:
    return [t["value_today"] for t in body["trades"]]


def cva(body: dict) -> float:
    return body["adjustments"]["cva"]["value"]


def without_smiles(monkeypatch, run):
    """The same netting set as it was valued before: one volatility."""
    with monkeypatch.context() as m:
        m.setattr(
            "api.app.xva.calculation._on_their_smiles",
            lambda specs, rates, equity, *rest: equity,
        )
        return run()


@pytest.mark.parametrize("asked", [{}, ON], ids=["one volatility", "by period"])
def test_every_option_is_worth_black_at_its_own_volatility(smiles, asked):  # noqa: F811
    strikes = (70.0, 85.0, 100.0, 115.0, 130.0)
    legs = [
        _option(k, call=c, years=y)
        for y in (1, 2)
        for k in strikes
        for c in (True, False)
    ]
    body = ledger(_pf(*legs, quantity=1.0), **asked)
    got = values(body)
    for n, y in enumerate((1, 2)):
        pairs = [got[10 * n + 2 * i : 10 * n + 2 * i + 2] for i in range(5)]
        # The forward and the discount come from the parities, which hold.
        parity = [c - p for c, p in pairs]
        discount = (parity[0] - parity[4]) / 60.0
        forward = 70.0 + parity[0] / discount
        for k, d in zip(strikes, parity, strict=True):
            assert d == pytest.approx(discount * (forward - k), abs=1e-6)
        tenor = body["trades"][10 * n]["tenor"]
        for k, (call, put) in zip(strikes, pairs, strict=True):
            vol = smiles["smile"].implied_vol(k, tenor)
            vega = forward * discount * math.sqrt(tenor) * 0.4
            expected = discount * black(forward, k, vol * math.sqrt(tenor), True)
            # A basis point of volatility.
            assert call == pytest.approx(expected, abs=1.5e-4 * vega)
    (share,) = body["market"]["equities"]
    one, two = share["option_smiles"]
    assert one["expiry"] < 1.01 < two["expiry"]
    for s in (one, two):
        assert not s["cut_low"] and not s["cut_high"]
        assert s["low"] < 70.0 and s["high"] > 130.0
        for k, v in zip(s["strikes"], s["volatilities"], strict=True):
            assert v == pytest.approx(smiles["smile"].implied_vol(k, s["expiry"]))
    assert not any("without the smile" in w for w in body["warnings"])


def test_an_option_alone_keeps_its_value(smiles, monkeypatch):  # noqa: F811
    """The share is calibrated on it: its value was right, and its exposure
    alone moves, by the shape of the smile."""

    def run():
        return ledger(_pf(_option(100.0), quantity=1000.0))

    before, after = without_smiles(monkeypatch, run), run()
    assert before["market"]["equities"][0]["option_smiles"] == []
    assert after["value_today"] == pytest.approx(before["value_today"], rel=2e-4)
    assert cva(after) == pytest.approx(cva(before), rel=0.03)


def test_a_call_spread_stays_within_its_width(smiles):  # noqa: F811
    """Bought in two trades of opposite quantities."""
    pf = _pf(_option(90.0), _option(110.0), quantity=1.0)
    pf.transactions[1].quantity = -1.0
    body = ledger(pf, pfe_confidence=0.99)
    assert 0.0 < body["value_today"] < 20.0
    assert max(body["exposure"]["pfe"]) <= 20.0
    assert max(body["exposure"]["ene"]) == pytest.approx(0.0, abs=1e-9)


def test_a_digital_has_the_probability_of_the_smile(smiles):  # noqa: F811
    digital = _book("digital-call", {"strike": 1.02, "payout": 1.0})
    (alone,) = ledger(_pf_of(digital))["trades"]
    beside = [
        _option(alone["fixed_rate"] + h, expiry=digital.expiry) for h in (-0.05, 0.05)
    ]
    body = ledger(_pf_of(digital, *beside, _option(100.0, years=2)))
    digit, low, high, _ = values(body)
    assert digit == pytest.approx((low - high) / 0.1, rel=5e-3)
    assert not any("depends on the smile" in w for w in body["warnings"])


def test_an_american_is_dearer_than_its_european(smiles):  # noqa: F811
    legs = [
        _option(k, call=False, product=product)
        for k in (80.0, 120.0)
        for product in ("american_vanilla", "vanilla")
    ]
    a80, e80, a120, e120 = values(ledger(_pf(*legs, quantity=1.0)))
    assert a80 > e80 > 0 and a120 > e120
    assert a120 >= 20.0 * 0.99


def test_with_a_jump_they_keep_one_volatility_and_it_is_said(
    smiles, monkeypatch  # noqa: F811
):
    pf = _pf(_option(100.0), _option(80.0, call=False, years=1), quantity=1000.0)

    def run(**more):
        return ledger(pf, **more)

    jumped = run(jump_at_default={"AAA": -0.3})
    flat = without_smiles(monkeypatch, run)
    assert jumped["market"]["equities"][0]["option_smiles"] == []
    assert values(jumped) == values(flat)
    assert values(run())[1] > 1.02 * values(flat)[1]
    assert any("not with its smile" in w for w in jumped["warnings"])
    assert any("without the smile" in w for w in jumped["warnings"])


def test_a_share_without_a_chain_is_as_it_was(monkeypatch):
    pf = _pf(_option(100.0), _option(80.0, call=False, years=1), quantity=1000.0)
    body = ledger(pf)
    before = without_smiles(monkeypatch, lambda: ledger(pf))
    assert body["adjustments"] == before["adjustments"]
    assert body["warnings"] == before["warnings"]
    assert any("without the smile" in w for w in body["warnings"])


def _with_smile(monkeypatch, implied_vol):
    class Quoted(vol_smile.Smile):
        def implied_vol(self, K, T):
            return implied_vol(K, T)

    given = Quoted(**vars(smile()))
    monkeypatch.setattr(portfolio_models, "_smile", lambda *a: given)


def test_quotes_with_an_arbitrage_are_refused_or_cut_and_named(monkeypatch):
    pf = _pf(_option(100.0), _option(50.0, call=False, years=1), quantity=1000.0)
    # A volatility that falls too fast with the strike around the forward.
    _with_smile(monkeypatch, lambda K, T: 0.45 - 0.25 * math.tanh((K - 100.0) / 3.0))
    body = ledger(pf)
    assert body["market"]["equities"][0]["option_smiles"] == []
    said = [w for w in body["warnings"] if "cannot be used" in w]
    assert len(said) == 2 and "AAA at 12 months" in said[0]
    assert any("without the smile" in w for w in body["warnings"])
    # One in the wing alone: the smile is followed as far as it goes, and the
    # put struck beyond is named.
    _with_smile(monkeypatch, lambda K, T: 0.2 + 1.5 * max(0.0, 0.55 - K / 100.0))
    body = ledger(pf)
    one, two = body["market"]["equities"][0]["option_smiles"]
    assert one["cut_low"] and two["cut_low"] and not one["cut_high"]
    assert 50.0 < one["low"] < 60.0
    (said,) = [w for w in body["warnings"] if "holds an arbitrage" in w]
    assert "12 months" in said and "struck at 50 " in said


def test_the_vega_is_that_of_the_whole_smile(smiles):  # noqa: F811
    pf = _pf(_option(100.0), _option(75.0, call=False, years=1), quantity=1000.0)
    body = risks(pf, seed=5).json()
    (vega,) = [
        q
        for q in body["second_factor"]
        if q["label"].startswith("market volatility of AAA")
    ]
    h, moved = 1e-4, {}
    for sign in (+1, -1):
        smiles["smile"] = smile(sign * h)
        moved[sign] = risks(pf, seed=5).json()["adjustments"]["cva_unilateral"]
    finite = (moved[1]["value"] - moved[-1]["value"]) / (2 * h)
    # The model moves every volatility of the smile in proportion.
    assert vega["level"] * vega["cva_unilateral"]["value"] == pytest.approx(
        finite, rel=2e-3
    )


def test_the_sensitivities_are_those_of_the_valuation(
    smiles, monkeypatch  # noqa: F811
):
    pf = _pf(_option(100.0), _option(75.0, call=False, years=1), quantity=1000.0)

    def unilateral():
        body = risks(pf, paths=5000).json()["adjustments"]["cva_unilateral"]
        return body["value"], ledger(pf, paths=5000)["adjustments"]["cva_unilateral"]

    on_the_smile, valued = unilateral()
    flat, _ = without_smiles(monkeypatch, unilateral)
    # The same paths: far closer than the smile moves them.
    assert on_the_smile == pytest.approx(valued, rel=1e-3)
    assert abs(on_the_smile / flat - 1.0) > 0.01


def test_what_is_not_on_a_smile_is_said(monkeypatch):
    """One expiry refused, the other accepted: the options are named."""
    pf = _pf(
        _option(100.0),
        _option(90.0),
        _option(80.0, call=False, years=1),
        quantity=1000.0,
    )
    steep = lambda K: 0.45 - 0.25 * math.tanh((K - 100.0) / 3.0)  # noqa: E731
    _with_smile(monkeypatch, lambda K, T: steep(K) if T > 1.5 else 0.25)
    body = ledger(pf)
    (one,) = body["market"]["equities"][0]["option_smiles"]
    assert one["expiry"] == pytest.approx(1.0, abs=0.02)
    (said,) = [w for w in body["warnings"] if "without the smile" in w]
    assert said.count("struck at") == 1 and "The other options" not in said
    names = [t["description"] for t in body["trades"]]
    assert names[0] in said and names[1] in said and names[2] not in said
    assert any("the forward of the option chain" in w for w in body["warnings"])


def test_a_script_beside_an_option_on_the_smile_of_its_share_is_said(
    smiles,  # noqa: F811
):
    barrier = _book("up-and-out-call", {"strike": 1.0, "barrier": 1.3})

    def said(share):
        body = ledger(_pf_of(barrier, _option(100.0, underlying=share), quantity=100.0))
        assert any(e["option_smiles"] for e in body["market"]["equities"])
        return [w for w in body["warnings"] if "hedges a script" in w]

    (one,) = said("AAA")
    assert "The options on AAA are" in one
    assert said("BBB") == []


def test_the_record_holds_the_hash_of_the_smiles(smiles):  # noqa: F811
    response = XvaResponse.model_validate(ledger(_pf(_option(90.0), _option(100.0))))
    record = xva_record.payload(XvaRequest(portfolio="ledger"), response, trades=True)
    assert xva_record.SMILE_SCHEME in record.engine.scheme
    (read,) = [i for i in record.market_inputs if i.name == "option_smiles:AAA"]
    assert read.value_hash


def test_an_expiry_without_a_smile_of_its_own_is_not_mapped():
    """The library reads a smile at its own expiry alone."""
    asset = {
        "name": "AAA",
        "spot": 100.0,
        "dividend_yield": 0.0,
        "volatility": 0.2,
        "rate_correlation": 0.0,
    }
    curve = ([1.0, 5.0], [0.96, 0.82])
    got = qm.xva_share_smile(
        lambda k: 0.2 - 0.1 * math.log(k / 100.0), *curve, (0.03, 0.01), asset, 1.0
    )
    trade = {"kind": "asset_option", "asset": "AAA", "strike": 80.0, "is_call": False}
    credit = ([10.0], [0.02])

    def run(smiles):
        return qm.xva_netting_set(
            *curve,
            (0.03, 0.01),
            [{**trade, "expiry": 1.0}, {**trade, "expiry": 2.0}],
            credit,
            credit,
            paths=1000,
            foreign={"assets": [{**asset, "smiles": smiles}]},
        )["trade_values_today"]

    flat, mapped = run([]), run([(1.0, got["quotes"])])
    assert mapped[0] > 1.05 * flat[0] and mapped[1] == flat[1]
    assert got["low"] < 80.0 < got["high"]
    with pytest.raises(RuntimeError, match="smile"):
        qm.xva_share_smile(lambda k: -0.1, *curve, (0.03, 0.01), asset, 1.0)


def test_next_to_a_trade_in_euros(euro_history, smiles, monkeypatch):  # noqa: F811
    legs = [
        _forward(),
        _option(80.0, call=False, years=1),
        _option(100.0),
        _option(90.0, underlying="BBB"),
    ]
    pf = _pf(*legs, quantity=1000.0)
    after = ledger(pf)
    before = without_smiles(monkeypatch, lambda: ledger(pf))
    assert [len(e["option_smiles"]) for e in after["market"]["equities"]] == [2, 1]
    # The trade in euros keeps its value, the put gets that of its strike.
    assert after["trades"][0]["value_today"] == before["trades"][0]["value_today"]
    assert values(after)[1] > 1.02 * values(before)[1]
    r = risks(pf)
    assert r.status_code == 200, r.text
