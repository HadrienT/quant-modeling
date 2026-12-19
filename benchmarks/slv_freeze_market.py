"""Freeze one ticker's stored market into the text fixture the SLV repricing
bench reads (issue #432, lot 0): benchmarks/slv_repricing.cpp.

The market is built exactly as the API builds it (market_snapshot.
local_vol_market, then stochastic_vol's Heston fit), so the bench measures
the leverage production calibrates, on a market that no longer moves under
it. Run from the repository root, with the API's environment (QM_OPTION_DATA,
QM_VOL_SURFACE, PG*) pointing at the data-ingest database:

    python benchmarks/slv_freeze_market.py SPY 2026-12-04 \
        benchmarks/data/slv_spy_2026-12-04.txt

A fifth argument sets a flat rate (QM_OPTION_DATA=legacy needs one: 0.04 in
#651).

Reads only. The audit trail goes to the local spool (QM_AUDIT_SINK unset):
never run it against the production platform.

Format, one record per line, `#` for comments:
    key value...           scalars and vectors (K_grid, T_grid, sigma_loc
                           K-major, curve_times / curve_forwards / curve_dfs)
    heston v0 kappa theta xi rho
    slice ttm a b rho m sigma k_lo k_hi
                           the surface's SVI slices (k = ln K / F(T) on the
                           curve's forward) and the log-moneyness band their
                           quotes covered
"""

from __future__ import annotations

import sys
from datetime import date
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "api"))

import quantmodeling as qm  # noqa: E402

from market_settings import production_market  # noqa: E402

from app import market_snapshot, stochastic_vol  # noqa: E402


def _fmt(values) -> str:
    return " ".join(repr(float(v)) for v in values)


def main() -> None:
    if len(sys.argv) not in (4, 5):
        sys.exit(__doc__)
    production_market()
    ticker, day, out = sys.argv[1], date.fromisoformat(sys.argv[2]), Path(sys.argv[3])
    # An optional flat rate: QM_OPTION_DATA=legacy has no market discount.
    rate = float(sys.argv[4]) if len(sys.argv) == 5 else None
    m = market_snapshot.local_vol_market(ticker, rate, day)
    strikes, ttms, vols = stochastic_vol.heston_targets(m)
    fit = qm.calibrate_heston(strikes, ttms, vols, m.spot, m.rate, m.dividend)
    h = [float(fit[k]) for k in stochastic_vol.HESTON_KEYS]
    feller = 2 * h[1] * h[2] / h[3] ** 2

    lines = [
        f"# {ticker} market of {m.valuation_date.isoformat()}, frozen by "
        "benchmarks/slv_freeze_market.py",
        f"# option data {m.option_data}, surface {m.surface_model}; Heston fit "
        f"iv_rmse {float(fit['iv_rmse']):.4f}, Feller ratio {feller:.3f}",
        f"ticker {ticker}",
        f"snapshot {m.valuation_date.isoformat()}",
        f"spot {m.spot!r}",
        f"rate {m.rate!r}",
        f"dividend {m.dividend!r}",
        f"heston {_fmt(h)}",
    ]
    if m.curve is not None:
        lines += [
            f"curve_times {_fmt(m.curve.times)}",
            f"curve_forwards {_fmt(m.curve.forwards)}",
            f"curve_dfs {_fmt(m.curve.discounts)}",
        ]
    lines += [
        f"K_grid {_fmt(m.K_grid)}",
        f"T_grid {_fmt(m.T_grid)}",
        f"sigma_loc {_fmt(m.sigma_loc_flat)}",
    ]
    for s in m.surface_slices():
        lines.append(
            "slice "
            + _fmt(
                [s["ttm"], s["a"], s["b"], s["rho"], s["m"], s["sigma"]]
                + [s["k_lo"], s["k_hi"]]
            )
        )
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("\n".join(lines) + "\n")
    print(f"{out}: {len(m.surface_slices())} slices, Heston {h}, Feller {feller:.3f}")


if __name__ == "__main__":
    main()
