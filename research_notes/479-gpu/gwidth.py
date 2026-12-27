"""Gamma of SPOT-fixed-strike trades from differences of the GPU adjoint delta (same Sobol points) over several widths; local vol fixed in strike."""

import os, sys

sys.path.insert(0, os.environ["G2"])
import explain479 as x, surf479 as s

s.CACHE = os.environ["G2"] + "/cache"
for tk in ("SPY", "TSLA", "NVDA", "QQQ"):
    b = s.build(tk, "2026-12-04")
    for n in s.NAMES:
        w = x.world(b[n]["market"])
        S0 = w["spot"]
        for tr, script in list(x.trades(round(S0)).items())[:2]:
            out = []
            for h in (0.0025, 0.005, 0.01, 0.02, 0.04, 0.08):
                u, d = (
                    x.value(script, w, True, S0 * (1 + z))["greeks"]["delta"]
                    for z in (h, -h)
                )
                out.append("%.5f" % ((u - d) / (2 * h * S0)))
            print(tk, tr, n, "h=.25% .5% 1% 2% 4% 8%:", *out, flush=True)
