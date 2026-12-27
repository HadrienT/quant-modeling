"""Issue #479: what each surface's own Dupire grid reprices, against every quote (forward PDE,
vega-weighted rms in bp of implied vol, total / put wing k <= -0.15), and its roughness.
"""

import os

import surf479 as s

h = s.h
h.PDE = int(os.environ.get("PDE", "1000"))
for case in os.environ.get("CASES", "SPY:2026-12-04").split(","):
    tk, day = case.split(":")
    b = s.build(tk, day)
    s.g.TICKER, s.g.DAY = tk, s.date.fromisoformat(day)
    D = h.Data()
    for n in s.NAMES:
        m = b[n]["market"]
        out = h.summarize(
            h.lv_fit(D, (list(m.K_grid), list(m.T_grid), list(m.sigma_loc_flat), None))
        )
        r = b[n].get("rough") or {}
        print(
            tk,
            day,
            f"{n:10s}",
            "  ".join(f"{k}: {a:.1f}/{w:.1f}" for k, (a, w) in out.items()),
            " TV%",
            {k: round(v) for k, v in r.items()},
            flush=True,
        )
