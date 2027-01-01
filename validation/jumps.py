"""What jumps in the spot do to the products of the Heston and autocall files.

Bates (1996) against Heston, both fitted by the site's own calibrations to the
same points of the frozen SPY surface, then Bates with the number of jumps a
year held and the seven other parameters fitted again: the vanillas accept them
all, so the products' moves along that line are what they leave open (WP 43
§ 3). The fit of this surface asks for small jumps, so two more rows impose
larger ones and fit Heston's five parameters around them: the jumps Bakshi, Cao
and Chen (1997) found in S&P 500 options, and a crash of 20 % every ten years.
"""

from __future__ import annotations

import math
from functools import lru_cache
from typing import Callable, Dict, List

import numpy as np
import quantmodeling as qm
from scipy.optimize import least_squares

from api.app import jump_models as jm

from . import common as co
from .heston import site

#: The rows after Heston's: the site's Bates fit, then these intensities held.
HELD = jm.PROFILE_INTENSITIES
#: (label, jumps a year, mean log-size, its deviation), held as they are. The
#: first: Bakshi, Cao and Chen, "Empirical performance of alternative option
#: pricing models", J. Finance 52(5), 1997, Table III, all options; rounded as
#: the calibration's prior is (jump_calibration.cpp). The second is ours.
IMPOSED = (("published", 0.59, -0.05, 0.07), ("crash", 0.1, -0.2, 0.1))
SEEDS = 8


def _around(jumps, surface, start: Dict[str, float]) -> Dict:
    """Heston's parameters fitted around jumps that do not move."""
    held = dict(zip(("jump_intensity", "jump_mean", "jump_vol"), jumps))

    def params(x) -> Dict[str, float]:
        v0, kappa, theta, xi = np.exp(x[:4])
        heston = dict(v0=v0, kappa=kappa, theta=theta, xi=xi, rho=np.tanh(x[4]))
        return {**{k: float(v) for k, v in heston.items()}, **held}

    def errors(x):
        e = np.array(qm.jump_iv_errors("bates", *surface, params(x))["iv_errors"])
        return np.where(np.isfinite(e), 100 * e, 20.0)

    x0 = [*(math.log(start[k]) for k in ("v0", "kappa", "theta", "xi"))]
    fit = least_squares(errors, [*x0, math.atanh(start["rho"])], x_scale=0.1)
    return {"params": params(fit.x), "rmse": float(np.sqrt(np.mean(fit.fun**2)))}


@lru_cache(None)
def fits(path) -> List[Dict]:
    """Heston, Bates, and the profile of Bates: parameters and misfit (vol
    points) on the points the site fits Bates to."""
    stored = site.stored(co.read_market(path))
    K, T, V = jm.targets(stored)
    surface = (K, T, V, stored.spot, stored.rate, stored.dividend)
    h = qm.calibrate_heston(*surface)
    bates = jm._calibrate(stored, "bates")
    rows = [
        {
            "label": "heston",
            "params": {k: float(h[k]) for k in jm.HESTON_KEYS},
            "rmse": 100 * float(h["iv_rmse"]),
        },
        {"label": "bates", "params": bates.params, "rmse": 100 * bates.iv_rmse},
    ]
    rows += [
        {"label": "held", "params": p["params"], "rmse": 100 * p["iv_rmse"]}
        for p in bates.profile
    ]
    rows += [
        {"label": label, **_around(jumps, surface, rows[0]["params"])}
        for label, *jumps in IMPOSED
    ]
    return rows


def engine(params: Dict[str, float]) -> Dict:
    """validation.common.price's arguments for a row of fits()."""
    if "jump_intensity" not in params:
        return {"model": "heston", "heston": params}
    return {
        "model": "bates",
        "variance_scheme": "qe",
        **{k: v for k, v in jm.engine_inputs("bates", params).items() if k != "vol"},
    }


def pooled(one: Callable[[Dict, int], float], params: Dict) -> Dict:
    """Mean and standard error over independent seeds of `one(engine, seed)`."""
    x = np.array([one(engine(params), seed) for seed in range(1, SEEDS + 1)])
    return {
        "price": float(x.mean()),
        "se": float(x.std(ddof=1) / math.sqrt(len(x))),
    }


def summary(rows: List[Dict], names) -> Dict:
    """The move of Bates against Heston, and the range over every fit with
    jumps."""
    out = {}
    for n in names:
        base, x = rows[0][n]["price"], [r[n]["price"] for r in rows[1:]]
        out[n] = {
            "move": x[0] - base,
            "se": math.hypot(rows[0][n]["se"], rows[1][n]["se"]),
            "low": min(x) - base,
            "high": max(x) - base,
        }
    return out


def table(d: Dict, names: Dict[str, str], digits: int = 1) -> str:
    """section_jumps' rows, in Markdown: the moves from Heston's price."""
    from .autocall_slv.tables import num
    from .autocall_slv.tables import table as markdown

    labels = {
        "heston": "Heston, no jump",
        "bates": "**Bates, the site's fit**",
        "held": "Bates, number of jumps held",
        "published": "Bates, jumps of Bakshi, Cao and Chen (1997) held",
        "crash": "Bates, a 20 % crash every ten years held",
    }
    base, lines = d["rows"][0], []
    for r in d["rows"]:
        p = r["params"]
        jump = (
            (
                num(p["jump_intensity"]),
                f"{num(100 * p['jump_mean'], 1, True)} ± {num(100 * p['jump_vol'], 1)}",
            )
            if "jump_intensity" in p
            else ("0", "")
        )
        cells = [
            (
                f"{num(r[n]['price'], digits)} ± {num(r[n]['se'], 2)}"
                if r is base
                else f"{num(r[n]['price'] - base[n]['price'], digits, True)} ± "
                + num(math.hypot(r[n]["se"], base[n]["se"]), 2)
            )
            for n in names
        ]
        lines.append((labels[r["label"]], *jump, num(r["rmse"]), *cells))
    head = (
        "Model",
        "Jumps a year",
        "Log-size of one, %: mean ± spread",
        "Misfit, vol points",
    )
    return markdown((*head, *names.values()), lines)
