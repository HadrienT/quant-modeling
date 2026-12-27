"""Gamma at the spot by the PDE: its own local value, and central differences of its delta over h, local vol fixed in strike."""

import copy, os, sys

sys.path.insert(0, os.environ["G2"])
import exotics479 as e, surf479 as s

s.CACHE = os.environ["G2"] + "/cache"
print(
    "ticker product surface | gamma pde local | h=.5% 1% 2% 5% | delta: local, by bump of price"
)
for tk in ("SPY", "TSLA", "NVDA", "QQQ"):
    b = s.build(tk, "2026-12-04")
    for row, slug, terms, mat in e.PRODUCTS:
        if row not in ("put 90% 3m", "call ATM 1y", "UO call 100/120 1y"):
            continue
        for n in s.NAMES:
            m = b[n]["market"]
            r = {}
            for z in (0, 0.005, -0.005, 0.01, -0.01, 0.02, -0.02, 0.05, -0.05):
                q = copy.copy(m)
                q.spot = m.spot * (1 + z)
                s.use(q)
                p, _ = (
                    e.run(
                        tk,
                        m.valuation_date,
                        "local_vol",
                        slug,
                        {k: v / (1 + z) for k, v in terms.items()},
                        mat,
                        engine="pde",
                        notional=1000.0 * (1 + z),
                    )
                    if False
                    else e.run(
                        tk,
                        m.valuation_date,
                        "local_vol",
                        slug,
                        {k: v / (1 + z) for k, v in terms.items()},
                        mat,
                        engine="pde",
                    )
                )
                r[z] = p
            f = lambda z: r[z].npv
            print(
                tk,
                row,
                n,
                "| %.5f |" % r[0].greeks.gamma,
                " ".join(
                    "%.5f"
                    % ((r[h].greeks.delta - r[-h].greeks.delta) / (2 * h * m.spot))
                    for h in (0.005, 0.01, 0.02, 0.05)
                ),
                "| %.4f %.4f npv %.4f"
                % (r[0].greeks.delta, (f(0.01) - f(-0.01)) / (0.02 * m.spot), f(0)),
                flush=True,
            )
