# Book valuation: `quantmodeling.value_book`

The entry point an execution service (quant-trading, ADR-010 and ADR-021 there) calls in process to
value a live book of listed equity derivatives (#566). It takes plain data and returns, for each
position, the mark, the implied vol and the method that produced them, the greeks, a spot x vol grid
and named scenarios, summed per underlying and for the book, plus a replay record.

C++: `include/quantModeling/pricers/book_valuation.hpp` (`book::value_book`). Binding:
`bindings/python/bind_book.cpp`. Tests: `tests/testBookValuation.cpp`, `tests/testPDECashDividend.cpp`,
`api/tests/test_book_valuation.py`.

## Request

Every number may be a decimal string (`"6100.5"`) or a number; both give the same doubles.

```python
request = {
    "as_of": "2026-12-14T15:00:00Z",          # ISO-8601 with Z or +HH:MM
    "underlyings": {"SPX": "6000", "AAPL": "231.4"},    # spot of each underlying
    "market": {
        "rate": "0.04",                        # flat zero rate (continuous), or
        "rate_curve": {"dates": ["2027-03-19", ...], "zero_rates": ["0.043", ...]},
        "underlyings": {                       # per underlying; a rate here overrides
            "SPX":  {"dividend_yield": "0.013", "vol": "0.18"},
            "AAPL": {"dividend_yield": "0",
                     "dividends": [{"ex_date": "2027-02-09", "amount": "0.26"}],
                     "vol_surface": {"expiries": ["2027-01-15", "2027-03-19"],  # or years
                                     "strikes": ["200", "230", "260"],
                                     "vols": [["0.30", "0.27", "0.26"], ["0.29", "0.26", "0.25"]]}},
        },
    },
    "positions": [
        {"key": "SPXW 2027-01-15 6100 C", "underlying": "SPX",
         "instrument": "option",               # default; or "future" (no right/strike)
         "right": "C", "strike": "6100", "expiry": "2027-01-15",
         "exercise_style": "european",         # or "american"
         "settlement_type": "cash",            # "cash" | "physical": checked, does not change the value
         "settlement_time": "PM",              # "AM" (09:30 New York), "PM" (16:00) or "HH:MM";
                                               # or "expiry_time": an ISO instant instead
         "multiplier": "100", "quantity": -2,
         "mark": "60.25",                      # optional: the implied vol is backed out of it
         "vol": None},                         # optional: an implied vol given outright
    ],
    "grid": {"spot_shocks": [-0.1, -0.05, 0, 0.05, 0.1],   # relative
             "vol_shocks": [-0.05, 0, 0.05]},             # absolute vol points / 100
    "scenarios": [{"name": "1987-10-19", "spot_shock": "-0.2", "vol_shock": "0.25",
                   "spot_shocks": {"AAPL": "-0.25"},        # per-underlying overrides
                   "vol_shocks": {}}],
    "threads": 8,                              # does not change the numbers
    "pde": {"space_steps": 800, "time_steps": 400},        # the defaults
    "strict": False,                           # True: no default is substituted (below)
}
```

**Strict mode (#658).** By default the wheel fills a few omitted fields with a convenient value:
a missing rate is 0, a missing `dividend_yield` 0, `settlement_time` `"PM"`, `exercise_style`
`"european"`, `multiplier` 1 and `grid` an 11 x 4 default. For an execution service that must fail
closed, `"strict": true` makes each of them required: its absence raises `ValueError` with the
field's name (`underlying SPX dividend_yield is missing (strict mode: ...)`), like a missing
`as_of`. The rate counts as given when `rate` or `rate_curve` is in `market` or in the
underlying's own entry; `settlement_time` is required only without `expiry_time`, `exercise_style`
only for options; `grid` needs both `spot_shocks` and `vol_shocks`. Strict mode changes no number:
a strict request that passes gives the same answer and replay digest as without the flag.

Times are ACT/365 from `as_of` to the instant: an expiry at its settlement time in New York
(EST/EDT handled), a surface or rate-curve date at that day's close, an ex-date at that day's open
(the spot drops at the open). Numbers instead of dates are years. Dividends with an ex-date before
`as_of` are already in the spot and are dropped.

**Who supplies the market (the open point of #566).** The caller does, from its own data: the
spots, the rates, the dividends and, for each option, either its quoted mark (the mid of the chain
for that contract) or an implied-vol surface. With a mark, the implied vol is the one that makes
the position's own pricer (European or American, dividends included) reprice the mark; the greeks
and the grid are then taken at that vol. Without a mark, the vol comes from the surface (linear in
strike, flat beyond; linear in total variance between expiries, flat vol outside) or the flat
`vol`. The wheel does not calibrate a raw chain inside `value_book`; a caller that wants a smooth
surface calibrates it first (`calibrate_vol_surface` gives SVI slices from raw quotes) and passes it
sampled on a strike x expiry grid.

Order of precedence for a position's vol: `vol`, then `mark`, then the surface, then the flat vol;
none of them is an error.

## Answer

```python
answer = {
  "positions": {key: {
      "underlying", "method", "diagnostics", "time_to_expiry", "rate", "forward",
      "price", "implied_vol", "vol_source",          # "given" | "mark" | "surface" | "flat" | "none"
      "delta", "gamma", "vega", "theta",             # per unit, see conventions
      "discretisation_bias",                         # PDE only: its own error estimate, else None
      "dollars": {"value", "delta_shares", "delta_dollars", "gamma_shares_1pct",
                  "gamma_dollars_1pct", "vega_dollars", "theta_dollars"},
      "grid_prices": [[...]], "grid_pnl": [[...]],   # [spot shock][vol shock]
      "scenarios": {name: dollar P&L}}},
  "underlyings": {key: {"spot", <dollar fields>, "grid_pnl": [[...]], "scenarios": {name: pnl},
                        "market_used": {"rate" | "rate_curve": {"times", "zero_rates"},
                                        "dividend_yield", "dividend_count"}}},
  "total": {<dollar fields without the share counts>},
  "scenarios": {name: dollar P&L of the whole book},
  "grid": {"spot_shocks", "vol_shocks", "pnl": [[...]]},
  "build_info": {"build_sha", "library"},
  "replay": {"build_sha", "digest", "canonical_request", "request"},
}
```

Every position and every scenario of the request is in the answer; any position the library cannot
value raises `ValueError` or `RuntimeError` naming it, and nothing is returned (fail closed). Every
number is a finite float.

### Conventions

| Field | Meaning |
|---|---|
| `price` | per unit of the underlying (premium per share, index point), before the multiplier; a future's is its fair futures price |
| `delta` | dV/dS per point of the underlying |
| `gamma` | d2V/dS2 per point squared |
| `vega` | dV/dsigma per vol point (0.01) |
| `theta` | dV/dt per calendar day (1/365 year) at fixed spot and vol; ex-dates are fixed calendar dates |
| `dollars.value` | price x quantity x multiplier (for a future: its notional, not a P&L) |
| `delta_shares` | delta x quantity x multiplier: underlying-equivalent units |
| `delta_dollars` | delta_shares x spot |
| `gamma_shares_1pct` | change of delta_shares for a +1 % move: gamma x qty x mult x 0.01 x spot |
| `gamma_dollars_1pct` | gamma_shares_1pct x spot |
| `vega_dollars`, `theta_dollars` | vega, theta x quantity x multiplier |
| grid, scenarios | full revaluation, (shocked price - price) x qty x mult; spot S(1 + shock), vol sigma + shock floored at 0.001, sticky strike, rates, dividends and time unchanged |

Share counts add up within one underlying only, so `total` leaves them out.

### Methods

| Position | Method (`method`) | Pricer |
|---|---|---|
| European, no cash dividend before expiry | `black_scholes_analytic` | registry `EquityVanillaOption / BlackScholes / Analytic` (zero rate to expiry, dividend yield) |
| American, no cash dividend before expiry | `american_alo` | registry `EquityAmericanVanillaOption / BlackScholes / Analytic`: Andersen, Lake & Offengenden (2016) |
| European or American with cash dividends before expiry | `pde_cash_dividends` | `price_pde_local_vol` (1D PDE, flat vol) with `cash_dividend_times` / `amounts` |
| Future | `forward` | the cost-of-carry forward F = e^{(r-q)T} (S - sum D_i e^{-(r-q) t_i}) |

### Early exercise before an ex-date (the short-call risk)

A known cash dividend makes the spot drop by its amount at the ex-date, whatever its level
(Haug, Haug & Lewis 2003). The PDE applies V(t-, S) = V(t+, max(S - D, 0)) on its grid
(Vellekoop & Nieuwenhuis 2006) and, for an American, floors the value with the exercise value just
before the drop, so the holder's right to exercise a call on the eve of the ex-date is priced, and
the greeks of a short call carry it. Without a dividend yield that exercise is the only one
optimal (Merton 1973), which gives an exact oracle: one integral over the spot just before the
ex-date. Measured (`tests/testPDECashDividend.cpp`, S = 100, r = 5 %, vol 25 %, T = 1, D = 4 at
t = 0.5, 800 x 400): the PDE is within 1.3e-5 of it for strikes 80 to 110, where the early exercise is
worth 0.03 to 1.0; Europeans with dividends within 1e-5 of their integral; put-call parity to 1e-12.

Limits: cash dividends take a flat vol (a local-vol surface needs Buehler's pure process,
WP 33 §4.6) and no barrier.

## From one close to the next

`qm.explain_book({"open": request, "close": request, "vol_factors": ...})` takes two such requests on the
same positions and explains the change of value by greek and by risk factor
([WP 40](../blueprint/wp/40-exotic-desk.md)). The vol factors of an underlying are the same kind at both dates:
`qm.smile_node_curve` (seven vols a maturity) or `qm.smile_factor_curve` (level, skew and curvature).
`qm.value_notes`, `qm.note_fair_coupon` and `qm.explain_notes` do the same for autocallable notes on one
underlying, in the same terms plus an `event` line on observation days (WP 40, section 13). `qm.note_vol_shift` checks
the vegas of the last one: they add up to its `vega`, unless the fit of the local vol jumps (section 14).

## Replay

`answer["replay"]` holds the request as given (`request`), its canonical form after parsing
(`canonical_request`: every number with 17 significant digits, so it reads back to the same
doubles; `threads` left out), its FNV-1a 64 digest and the native build stamp. On the same build,
`quantmodeling.replay_book(answer["replay"])` returns the same numbers bit for bit, and
`replay_check = {"digest_matches", "same_build"}`. The valuation is deterministic: each position is
valued on its own in any thread, and the sums are taken in a fixed order afterwards, so `threads`
does not change a bit.

## References

- Andersen, L., Lake, M. and Offengenden, D. (2016), High-performance American option pricing,
  *Journal of Computational Finance* 20(1).
- Haug, E. G., Haug, J. and Lewis, A. (2003), Back to basics: a new approach to the discrete
  dividend problem, *Wilmott Magazine*, September.
- Merton, R. C. (1973), Theory of rational option pricing, *Bell Journal of Economics and
  Management Science* 4(1).
- Vellekoop, M. H. and Nieuwenhuis, J. W. (2006), Efficient pricing of derivatives on assets with
  discrete dividends, *Applied Mathematical Finance* 13(3).
