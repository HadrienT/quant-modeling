"""SA-CVA of a netting set with a second currency or shares: the capital is the
one worked by hand from the CVA revalued on every shifted market (issue #173).

The tables below are written out from the Basel framework, MAR50.54 to 50.73:
they are not read from the library."""

from __future__ import annotations

import copy
import math

import pytest
import quantmodeling as qm

from api.app.xva import sa_cva

TENORS = (1.0, 2.0, 5.0, 10.0, 30.0)
RATE_WEIGHTS = (0.0111, 0.0093, 0.0074, 0.0074, 0.0074)
RATE_CORRELATIONS = (
    (1.00, 0.91, 0.72, 0.55, 0.31),
    (0.91, 1.00, 0.87, 0.72, 0.45),
    (0.72, 0.87, 1.00, 0.91, 0.68),
    (0.55, 0.72, 0.91, 1.00, 0.83),
    (0.31, 0.45, 0.68, 0.83, 1.00),
)
SPREAD_TENORS = (0.5, 1.0, 3.0, 5.0, 10.0)

#: Relative to the size of the quote: small, the estimator has a kink wherever
#: a path's exposure changes sign.
BUMP = 1e-6

# The quoted tenors are the prescribed ones: a shift of the text is a shift of
# one quote.
DOLLAR = {
    "swap_rates": [(1.0, 0.041), (2.0, 0.040), (5.0, 0.039), (10.0, 0.041), (30.0, 0.0425)],
    "swaption_vols": [(1.0, 5.0, 0.0100), (2.0, 5.0, 0.0096), (5.0, 5.0, 0.0088), (1.0, 10.0, 0.0092)],
    "counterparty_spreads": [(t, 0.015) for t in SPREAD_TENORS],
}  # fmt: skip
EURO = {
    "swap_rates": [(1.0, 0.0215), (2.0, 0.0228), (5.0, 0.0256), (10.0, 0.0281), (30.0, 0.0290)],
    "swaption_vols": [(1.0, 2.0, 0.0086), (1.0, 5.0, 0.0080), (2.0, 5.0, 0.0078), (5.0, 5.0, 0.0070)],
    "spot": 1.12,
    "market_volatility": 0.08,
    "volatility_expiry": 3.0,
    "correlations": (0.35, 0.25, -0.30),
}  # fmt: skip


def share(name, spot, vol, rho, bucket=None):
    out = {
        "name": name,
        "spot": spot,
        "dividend_yield": 0.012,
        "market_volatility": vol,
        "volatility_expiry": 3.0,
        "rate_correlation": rho,
    }
    return out if bucket is None else {**out, "sa_cva_bucket": bucket}


SWAP = {
    "kind": "swap",
    "start": 0.0,
    "tenor": 6.0,
    "fixed_rate": 0.040,
    "payer": True,
    "notional": 1e6,
    "quantity": 1.0,
}
OPTIONS = [
    {
        "kind": "asset_option",
        "asset": name,
        "strike": strike,
        "expiry": expiry,
        "is_call": call,
        "notional": 1.0,
        "quantity": quantity,
    }
    for name, strike, expiry, call, quantity in (
        ("AAA", 105.0, 3.0, True, 2000.0),
        ("BBB", 48.0, 4.0, False, 3000.0),
        ("CCC", 400.0, 2.0, True, -250.0),
    )
]


def with_shares(buckets=(None, None, None)):
    return {
        **copy.deepcopy(DOLLAR),
        "trades": [SWAP, *OPTIONS],
        "foreign": {
            "assets": [
                share("AAA", 100.0, 0.25, 0.20, buckets[0]),
                share("BBB", 50.0, 0.35, -0.10, buckets[1]),
                share("CCC", 410.0, 0.18, 0.10, buckets[2]),
            ],
            "correlations": [[1, 0.4, 0.6], [0.4, 1, 0.3], [0.6, 0.3, 1]],
        },
    }


def with_euros():
    return {
        **copy.deepcopy(DOLLAR),
        "trades": [
            SWAP,
            {**SWAP, "currency": "foreign", "tenor": 7.0, "fixed_rate": 0.027},
            {
                "kind": "fx_forward",
                "notional": 8e5,
                "strike": 1.13,
                "maturity": 2.0,
                "quantity": 1.0,
            },
        ],
        "foreign": copy.deepcopy(EURO),
    }


def with_both():
    """Euros and two shares, in two buckets."""
    market = with_euros()
    market["trades"] += OPTIONS[:2]
    beside = ((0.15, 0.40), (-0.05, 0.10))
    market["foreign"]["assets"] = [
        {**s, "foreign_rate_correlation": f, "fx_correlation": x}
        for s, (f, x) in zip(
            (
                share("AAA", 100.0, 0.25, 0.20, 5),
                share("BBB", 50.0, 0.35, -0.10, 8),
            ),
            beside,
        )
    ]
    market["foreign"]["asset_correlations"] = [[1, 0.4], [0.4, 1]]
    return market


def run(market: dict) -> dict:
    """The run on a market given by its quotes, the euro curve and rate model
    rebuilt from them."""
    m = copy.deepcopy(market)
    foreign = m.pop("foreign", None)
    if foreign is not None and "swap_rates" in foreign:
        curve = qm.bootstrap_ois_curve([], foreign["swap_rates"])
        t, d = list(curve["times"]), list(curve["discount_factors"])
        hw = qm.calibrate_hull_white(t, d, t, d, foreign["swaption_vols"], 1, 1, None)
        foreign |= {
            "currency": "EUR",
            "domestic_currency": "USD",
            "discount_times": t,
            "discount_factors": d,
            "hull_white": (hw["mean_reversion"], hw["sigma"]),
        }
    return qm.xva_sensitivities(
        **m,
        own_hazard=([30.0], [0.01]),
        paths=1024,
        seed=11,
        threads=2,
        sector="financial",
        investment_grade=True,
        foreign=foreign,
    )


def shifted(market: dict, move) -> float:
    """The regulatory CVA's change per unit of `move`, which shifts a market
    in place by the size it is given."""
    values = []
    for sign in (1, -1):
        m = copy.deepcopy(market)
        move(m, sign * BUMP)
        values.append(run(m)["adjustments"]["cva_unilateral"]["value"])
    return (values[0] - values[1]) / (2 * BUMP)


def rate_shift(side, k):
    def move(m, x):
        quotes = side(m)["swap_rates"]
        quotes[k] = (quotes[k][0], quotes[k][1] + x)

    return move


def vol_shift(side):
    def move(m, x):
        side(m)["swaption_vols"] = [
            (e, t, v * (1 + x)) for e, t, v in side(m)["swaption_vols"]
        ]

    return move


def spread_shift(k):
    def move(m, x):
        t, s = m["counterparty_spreads"][k]
        m["counterparty_spreads"][k] = (t, s + x)

    return move


def scale(at, key):
    """The relative shift of one number, or of the same one of several shares."""

    def move(m, x):
        for holder in at(m):
            holder[key] *= 1 + x

    return move


def bucket(ws, rho):
    """(K_b, S_b) of MAR50.53."""
    n = range(len(ws))
    k = math.sqrt(sum(rho(i, j) * ws[i] * ws[j] for i in n for j in n))
    return k, max(-k, min(k, sum(ws)))


def across(buckets, gamma):
    n = range(len(buckets))
    return math.sqrt(
        sum(k * k for k, _ in buckets)
        + sum(
            gamma(i, j) * buckets[i][1] * buckets[j][1] for i in n for j in n if i != j
        )
    )


def rates_and_spread_by_hand(market, sides):
    """The interest-rate and credit-spread classes, from revaluations."""
    delta, vega = [], []
    for side in sides:
        s = [shifted(market, rate_shift(side, k)) for k in range(5)]
        delta.append(
            bucket(
                [w * x for w, x in zip(RATE_WEIGHTS, s)],
                lambda i, j: RATE_CORRELATIONS[i][j],
            )
        )
        v = shifted(market, vol_shift(side))
        vega.append((abs(v), v))
    s = [0.05 * shifted(market, spread_shift(k)) for k in range(5)]
    spread, _ = bucket(s, lambda i, j: 1.0 if i == j else 0.9)
    return {
        "capital_interest_rate_delta": across(delta, lambda i, j: 0.5),
        "capital_interest_rate_vega": across(vega, lambda i, j: 0.5),
        "capital_credit_spread_delta": spread,
    }


def check(sa, hand, rel):
    for name, value in hand.items():
        assert value > 0, name
        assert sa[name] == pytest.approx(value, rel=rel), name
    assert sa["capital"] == pytest.approx(sum(hand.values()), rel=rel)


def test_the_capital_of_two_currencies_is_that_of_shifted_markets():
    market = with_euros()
    sa = run(market)["sa_cva"]
    hand = rates_and_spread_by_hand(market, [lambda m: m, lambda m: m["foreign"]])
    here = lambda m: [m["foreign"]]  # noqa: E731
    hand["capital_fx_delta"] = 0.11 * abs(shifted(market, scale(here, "spot")))
    hand["capital_fx_vega"] = abs(shifted(market, scale(here, "market_volatility")))
    check(sa, hand, rel=2e-4)
    assert sa["capital_equity_delta"] == 0 == sa["capital_equity_vega"]
    assert sa["equities"] == []
    (euro,) = sa["currencies"]
    assert euro["currency"] == "EUR"
    assert (euro["fx_delta_risk_weight"], euro["fx_vega_risk_weight"]) == (0.11, 1.0)


def test_the_capital_of_shares_is_that_of_shifted_markets():
    market = with_shares()
    base = rates_and_spread_by_hand(market, [lambda m: m])

    def named(*names):
        return lambda m: [a for a in m["foreign"]["assets"] if a["name"] in names]

    def by_hand(groups, delta_weights, vega_weights, gamma):
        """`groups`: the shares of each bucket, moved together."""
        out = {}
        for key, name, weights in (
            ("spot", "capital_equity_delta", delta_weights),
            ("market_volatility", "capital_equity_vega", vega_weights),
        ):
            ws = [
                w * shifted(market, scale(named(*g), key))
                for g, w in zip(groups, weights, strict=True)
            ]
            out[name] = across([(abs(x), x) for x in ws], gamma)
        return {**base, "capital_fx_delta": 0.0, "capital_fx_vega": 0.0, **out}

    def checked(buckets, hand):
        sa = run(with_shares(buckets))["sa_cva"]
        assert sa["capital_fx_delta"] == 0 == sa["capital_fx_vega"]
        check(sa, {k: v for k, v in hand.items() if "fx" not in k}, rel=2e-4)
        return sa

    # Nothing said: all three are in the other sector, one factor at 70 %.
    sa = checked(
        (None, None, None),
        by_hand([("AAA", "BBB", "CCC")], [0.70], [1.0], None),
    )
    assert [e["bucket"] for e in sa["equities"]] == [11, 11, 11]
    # Two in bucket 5, one in bucket 8.
    sa = checked(
        (5, 5, 8),
        by_hand(
            [("AAA", "BBB"), ("CCC",)],
            [0.30, 0.50],
            [0.78, 0.78],
            lambda i, j: 0.15,
        ),
    )
    assert [e["name"] for e in sa["equities"]] == ["AAA", "BBB", "CCC"]
    assert [e["delta_risk_weight"] for e in sa["equities"]] == [0.30, 0.30, 0.50]
    assert sa["currencies"] == []
    # Three buckets: 5, an index in 12, and the other sector.
    checked(
        (5, 11, 12),
        by_hand(
            [("AAA",), ("BBB",), ("CCC",)],
            [0.30, 0.70, 0.15],
            [0.78, 1.0, 0.78],
            lambda i, j: 0.0 if 1 in (i, j) else 0.45,
        ),
    )


def test_the_capital_of_euros_and_shares_is_that_of_shifted_markets():
    market = with_both()
    hand = rates_and_spread_by_hand(market, (lambda m: m, lambda m: m["foreign"]))
    euro = lambda m: [m["foreign"]]  # noqa: E731
    hand["capital_fx_delta"] = 0.11 * abs(shifted(market, scale(euro, "spot")))
    hand["capital_fx_vega"] = abs(shifted(market, scale(euro, "market_volatility")))
    for name, key, weights in (
        ("capital_equity_delta", "spot", (0.30, 0.50)),
        ("capital_equity_vega", "market_volatility", (0.78, 0.78)),
    ):
        ws = [
            w * shifted(market, scale(lambda m, k=k: [m["foreign"]["assets"][k]], key))
            for k, w in enumerate(weights)
        ]
        hand[name] = across([(abs(x), x) for x in ws], lambda i, j: 0.15)
    r = run(market)
    check(r["sa_cva"], hand, 1e-4)
    # Next to the shares the exchange rate has a name too.
    about = [q["assets"] for q in r["second_factor"]]
    assert ["EUR/USD"] in about and ["EUR/USD", "BBB"] in about


def test_a_share_next_to_the_euro_gives_its_correlations_with_it():
    market = with_both()
    del market["foreign"]["assets"][1]["fx_correlation"]
    with pytest.raises(RuntimeError, match="fx_correlation"):
        run(market)
    market = with_both()
    del market["foreign"]["asset_correlations"]
    with pytest.raises(RuntimeError, match="asset_correlations"):
        run(market)


def test_a_bucket_changes_the_equity_class_and_nothing_else():
    one, other = run(with_shares()), run(with_shares((5, 5, 8)))
    for key in ("adjustments", "swap_rates", "second_factor", "model_risks"):
        assert one[key] == other[key]
    for key, value in one["sa_cva"].items():
        if not key.startswith(("capital_equity", "equities")) and key != "capital":
            assert other["sa_cva"][key] == value, key
    for wrong in (0, 14):
        with pytest.raises(Exception, match="between 1 and 13"):
            run(with_shares((wrong, None, None)))


def test_a_second_currency_without_its_quotes_has_no_capital():
    market = with_euros()
    curve = qm.bootstrap_ois_curve([], EURO["swap_rates"])
    foreign = {
        k: v for k, v in EURO.items() if k not in ("swap_rates", "swaption_vols")
    }
    foreign |= {
        "currency": "EUR",
        "discount_times": list(curve["times"]),
        "discount_factors": list(curve["discount_factors"]),
        "hull_white": (0.03, 0.008),
    }
    assert run({**market, "foreign": foreign})["sa_cva"] is None


def test_the_bucket_of_a_share():
    tickers = ["AAA", "^SPX", "^FCHI", "SPY"]
    buckets = sa_cva.equity_buckets(tickers, {"aaa": 8})
    # An index other than the S&P 500, or a fund on one, is not assumed.
    assert buckets == [
        (8, "given"),
        (12, "index"),
        (11, "unassigned"),
        (11, "unassigned"),
    ]
    assert sa_cva.equity_buckets(["^SPX"], {"^SPX": 13}) == [(13, "given")]
    said = " ".join(sa_cva.bucket_warnings(tickers, buckets, {"aaa": 8, "ZZZ": 3}))
    assert "^FCHI, SPY are not in the store" in said and "offsets a loss" in said
    assert "^SPX is taken as a qualified index" in said and "not checked" in said
    assert "no option on ZZZ" in said and "AAA" not in said
    assert sa_cva.bucket_warnings(["AAA"], [(8, "given")], {"AAA": 8}) == []


def test_each_hedge_acts_on_its_own_class():
    market = with_both()
    plain = run(market)["sa_cva"]
    classes = {
        "interest_rate_delta": "capital_interest_rate_delta",
        "interest_rate_vega": "capital_interest_rate_vega",
        "credit_spread": "capital_credit_spread_delta",
        "fx_delta": "capital_fx_delta",
        "fx_vega": "capital_fx_vega",
        "equity_delta": "capital_equity_delta",
        "equity_vega": "capital_equity_vega",
    }
    for hedge, hedged_class in classes.items():
        hedged = run({**market, "cva_hedges": {hedge: 1.0}})["sa_cva"]["hedged"]
        for name in classes.values():
            if name == hedged_class:
                assert hedged[name] < 0.5 * plain[name], (hedge, name)
            else:
                assert hedged[name] == pytest.approx(plain[name]), (hedge, name)
        # Protection on the counterparty is eligible under BA-CVA too.
        assert (hedged["market_risk_if_ineligible"] == 0) == (hedge == "credit_spread")
