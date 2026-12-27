"""Vega by quoted option (market_vega.py, the Dupire superbucket of lot 17h),
on a synthetic option chain run through the real pipeline: clean -> SVI ->
Dupire -> local-vol AAD -> superbucket. The property checked is the one a
desk would: the quote vegas add up to what moving the whole chain by one vol
point does to the price, recalibrated and repriced."""

import math
from datetime import date

import pytest
import quantmodeling as qm

from app import market_snapshot, market_vega, pricing_service, product_templates
from app.schemas import ScriptedProductRequest

SNAP = date(2026, 9, 11)
SPOT, RATE, DIV = 100.0, 0.03, 0.0
EXPIRIES = (0.25, 0.5, 1.0, 1.5)


def _iv(k: float, T: float) -> float:
    """A skewed smile: SVI total variance, put skew."""
    x = k - 0.02
    w = 0.03 * T + 0.12 * math.sqrt(T) * (-0.6 * x + math.sqrt(x * x + 0.15**2))
    return math.sqrt(w / T)


def _chain(shift: float = 0.0, expiries=EXPIRIES):
    n = lambda z: 0.5 * math.erfc(-z / math.sqrt(2))  # noqa: E731
    quotes = []
    for T in expiries:
        F = SPOT * math.exp((RATE - DIV) * T)
        for K in range(75, 136, 5):
            iv = _iv(math.log(K / F), T) + shift
            d1 = (math.log(F / K) + 0.5 * iv * iv * T) / (iv * math.sqrt(T))
            call = math.exp(-RATE * T) * (F * n(d1) - K * n(d1 - iv * math.sqrt(T)))
            q = qm.RawOptionQuote()
            q.strike, q.ttm, q.is_call = float(K), T, True
            q.bid, q.ask, q.last = call * 0.995, call * 1.005, call
            q.volume, q.open_interest = 100, 1000
            q.implied_vol, q.has_iv = iv, True
            quotes.append(q)
    return quotes


def _market(
    shift: float = 0.0, expiries=EXPIRIES, model: str = "svi"
) -> market_snapshot.LocalVolMarket:
    ms = market_snapshot
    r = qm.calibrate_vol_surface(
        _chain(shift, expiries),
        SPOT,
        RATE,
        DIV,
        ms.K_MIN,
        ms.K_MAX,
        ms.N_STRIKES,
        ms.N_MATURITIES,
        cleaning_params=qm.CleaningParams(),
        surface_model=model,
    )
    return ms.LocalVolMarket(
        ticker="TEST",
        valuation_date=SNAP,
        spot=SPOT,
        dividend=DIV,
        K_grid=r["K_grid"],
        T_grid=r["T_grid"],
        sigma_loc_flat=r["sigma_loc_flat"],
        svi_slices=[dict(s) for s in r["slices"]],
        rate=RATE,
        k_min=r["k_min"],
        k_max=r["k_max"],
        quoted_k_min=r["quoted_k_min"],
        n_strikes=len(r["K_grid"]),
        n_maturities=len(r["T_grid"]),
        surface_model=r["surface_model"],
    )


# Every surface (blueprint/wp/30-vol-surface.md): SVI slice by slice, eSSVI,
# whose superbucket goes through the term structure and the slices' arbitrage
# bounds, and Andreasen-Huge, through the forward equation (#917).
@pytest.fixture(params=market_snapshot.VOL_SURFACES)
def chain(request, monkeypatch):
    m = _market(model=request.param)
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: m)
    return m


def _req(**kw):
    base = dict(
        product="european-call",
        ticker="TEST",
        rate=RATE,
        valuation_date=SNAP,
        n_paths=16_000,
        seed=5,
    )
    return ScriptedProductRequest(**{**base, **kw})


def test_every_quote_gets_a_vega_with_its_error(chain):
    out = market_vega.market_vega(_req())
    n_quotes = sum(len(s["quotes"]) for s in chain.svi_slices)
    assert len(out.quotes) == n_quotes > 30
    assert all(q.std_error >= 0 for q in out.quotes)
    assert len(out.maturities) == len(EXPIRIES)
    assert out.total_vega > 0  # a call is long vol


def test_the_quote_vegas_add_up_to_moving_the_whole_chain(chain, monkeypatch):
    out = market_vega.market_vega(_req())
    h = 0.005  # half a vol point each way

    # the product the price route prices: started on the market date
    script = product_templates.start_on(
        product_templates.render("european-call", {}, SNAP), SNAP
    )

    def price(shift):
        m = _market(shift, model=chain.surface_model)
        total = 0.0
        for b in range(market_vega.BATCHES):
            total += qm.price_script(
                script,
                SPOT,
                RATE,
                DIV,
                0.0,
                SNAP.isoformat(),
                n_paths=16_000 // market_vega.BATCHES,
                seed=5 + b,
                model="local_vol",
                K_grid=m.K_grid,
                T_grid=m.T_grid,
                sigma_loc_flat=m.sigma_loc_flat,
                steps_per_year=52,
                historical_fixings={SNAP.isoformat(): [SPOT]},
            )["npv"]
        return total / market_vega.BATCHES

    bumped = (price(h) - price(-h)) / (2 * h) * 0.01  # per vol point
    assert out.total_vega == pytest.approx(bumped, rel=0.1, abs=4 * out.total_std_error)


@pytest.mark.parametrize("product", ["european-call", "phoenix-autocall"])
def test_it_prices_the_product_the_price_route_prices(chain, monkeypatch, product):
    # #577: not dated, the product starts on the market date with the spot as
    # its fixing -- the price route's script, not a forward start a week on
    seen = []
    real = qm.price_script

    def spy(script, *a, **kw):
        seen.append((script, kw.get("historical_fixings")))
        return real(script, *a, **kw)

    monkeypatch.setattr(qm, "price_script", spy)
    req = _req(product=product, n_paths=8_000)
    market_vega.market_vega(req)
    placed = pricing_service.place_term_sheet(req, product_templates.get(product))
    expected, fixings = pricing_service._fix_past(
        req, placed.script, SNAP, [SPOT], start_today=True
    )
    assert seen and all(s == expected and f == fixings for s, f in seen)
    assert min(product_templates._ISO.findall(expected)) == SNAP.isoformat()
    assert fixings == {SNAP.isoformat(): [SPOT]}


def test_the_vega_sits_at_the_product_maturity(chain):
    # A one-year European call: the maturities that bracket one year carry
    # most of the vega.
    out = market_vega.market_vega(_req())
    near = sum(m.vega for m in out.maturities if 0.5 <= m.ttm <= 1.5)
    assert near > 0.7 * out.total_vega


def test_the_maturities_before_the_product_carry_almost_none(chain):
    # Dupire: the price of a call depends on the surface at its own maturity
    # only. The grid's columns sit on both sides of every slice
    # (local_vol_maturities), so the earlier slices move it little.
    out = market_vega.market_vega(_req())
    early = [m for m in out.maturities if m.ttm < 0.9]
    assert early and all(abs(m.vega) < 0.1 * out.total_vega for m in early)


@pytest.mark.parametrize("model", ["svi", "essvi"])
def test_a_short_slice_stays_out_of_the_surface_and_gets_no_vega(monkeypatch, model):
    # A 0.02y expiry is below SurfaceSliceSelection::min_ttm: calibrated and
    # reported, but not a pillar of the local vol -- so none of its quotes
    # moves the price.
    m = _market(expiries=(0.02,) + EXPIRIES, model=model)
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: m)
    flags = {round(s["ttm"], 4): s["in_surface"] for s in m.svi_slices}
    assert flags == {0.02: False, 0.25: True, 0.5: True, 1.0: True, 1.5: True}
    out = market_vega.market_vega(_req())
    assert {round(q.ttm, 4) for q in out.quotes} == {0.25, 0.5, 1.0, 1.5}


def test_andreasen_huge_fits_a_short_expiry_the_vanillas_do_not_read(monkeypatch):
    # Its local vol starts at 0.01y (AndreasenHugeSettings::min_ttm): the
    # 0.02y quotes get their rows, next to nothing on a one-year call, and
    # the grid has more columns than asked for when its expiries need them.
    m = _market(expiries=(0.02,) + EXPIRIES, model="andreasen_huge")
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: m)
    flags = [(s["in_calibration"], s["in_surface"]) for s in m.svi_slices]
    assert flags == [(True, False)] + [(True, True)] * 4
    out = market_vega.market_vega(_req())
    short = [x for x in out.maturities if x.ttm < 0.1]
    assert len(short) == 1 and abs(short[0].vega) < 0.02 * out.total_vega
    assert "Andreasen-Huge" in out.method


def test_several_underlyings_are_refused():
    with pytest.raises(ValueError, match="one underlying"):
        market_vega.market_vega(
            _req(
                product="worst-of-call",
                ticker=None,
                underlyings=[{"ticker": "A"}, {"ticker": "B"}, {"ticker": "C"}],
            )
        )


@pytest.mark.skipif(not qm.gpu_devices(), reason="no CUDA device")
def test_on_the_gpu_the_superbucket_is_the_tapes(chain):
    # blueprint/wp/19-gpu.md lot G3: dV/dsigma_loc by the GPU's per-path
    # adjoint, on the tape's Philox paths (2 048 per batch, a multiple of the
    # tape's 64: the two means coincide), then the same superbucket.
    gpu = market_vega.market_vega(_req(device="gpu", n_paths=16_384))
    cpu = market_vega.market_vega(_req(device="cpu", rng="philox", n_paths=16_384))
    assert gpu.device == "gpu" and cpu.device == "cpu"
    assert "on the GPU" in gpu.method
    assert gpu.total_vega == pytest.approx(cpu.total_vega, rel=1e-8)
    for g, c in zip(gpu.quotes, cpu.quotes):
        assert g.vega == pytest.approx(c.vega, rel=1e-7, abs=1e-9)


def test_under_heston_the_vega_goes_through_hestons_calibration(chain, monkeypatch):
    # #653: model='heston' is the parameter risks chained through the Heston
    # fit (heston_quote_vega.py, tested there), not the local vol's.
    from app import heston_quote_vega

    seen = []
    monkeypatch.setattr(
        heston_quote_vega,
        "heston_market_vega",
        lambda req, m, placed: seen.append((req.model, m)) or "heston's",
    )
    assert market_vega.market_vega(_req(model="heston")) == "heston's"
    assert seen == [("heston", chain)]


def test_under_slv_the_local_vol_vega_says_what_slvs_would_need(chain, monkeypatch):
    from app import stochastic_vol

    monkeypatch.setattr(stochastic_vol, "calibrate_slv", lambda m: None)
    out = market_vega.market_vega(_req(model="slv", n_paths=8_000))
    assert out.model == "local_vol"
    assert out.notes == [market_vega.SLV_NOTE]
    assert "leverage" in out.notes[0] and "Fokker-Planck" in out.notes[0]
    assert market_vega.market_vega(_req(model="local_vol", n_paths=8_000)).notes == []


def test_a_refused_slv_has_no_vega_note(chain, monkeypatch):
    # issue #881: the note says the leverage reprices the vanillas. Refused,
    # it does not: 'slv' is the price's error, 'auto' the local vol it took.
    from app import stochastic_vol

    def refused(m):
        raise stochastic_vol.CalibrationRefused("held at its cap")

    monkeypatch.setattr(stochastic_vol, "calibrate_slv", refused)
    with pytest.raises(ValueError, match="'slv' cannot be calibrated: held at its cap"):
        market_vega.market_vega(_req(model="slv"))
    out = market_vega.market_vega(
        _req(product="double-barrier-call", model="auto", n_paths=8_000)
    )
    assert out.model == "local_vol" and out.notes == []
