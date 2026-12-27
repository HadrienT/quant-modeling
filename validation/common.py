"""What the validation files share: the frozen market, the notes as the site
prices them, and the library's price under each model.

The settings of the stochastic local vol are read from the API's own modules
(`api/app/stochastic_vol.py`), so that a change of production's settings
changes the numbers of the file.
"""

from __future__ import annotations

from dataclasses import dataclass, field, replace
from datetime import date
from pathlib import Path
from typing import Dict, List, Sequence, Tuple

import numpy as np
import quantmodeling as qm

from api.app import stochastic_vol as sv

ROOT = Path(__file__).resolve().parents[1]
LIBRARY = ROOT / "api/app/product_library"
SPY = ROOT / "benchmarks/data/slv_spy_2026-12-04.txt"
VALUATION = date(2026, 12, 4)


@dataclass(frozen=True)
class Market:
    spot: float
    rate: float
    dividend: float
    heston: Dict[str, float]
    curve_times: List[float]
    curve_forwards: List[float]
    curve_dfs: List[float]
    K_grid: List[float]
    T_grid: List[float]
    sigma_loc: List[float]
    slices: Tuple[Tuple[float, ...], ...]

    def curve(self) -> Dict[str, List[float]]:
        return dict(
            forward_times=self.curve_times,
            forwards=self.curve_forwards,
            forward_dfs=self.curve_dfs,
        )

    def with_heston(self, **over) -> "Market":
        return replace(self, heston={**self.heston, **over})


def read_market(path: Path = SPY) -> Market:
    """A market frozen by benchmarks/slv_freeze_market.py."""
    raw: Dict[str, List[float]] = {}
    slices = []
    for line in path.read_text().splitlines():
        key, _, rest = line.partition(" ")
        if key in ("#", "ticker", "snapshot"):
            continue
        values = [float(x) for x in rest.split()]
        if key == "slice":
            slices.append(tuple(values))
        else:
            raw[key] = values
    return Market(
        spot=raw["spot"][0],
        rate=raw["rate"][0],
        dividend=raw["dividend"][0],
        heston=dict(zip(sv.HESTON_KEYS, raw["heston"])),
        curve_times=raw["curve_times"],
        curve_forwards=raw["curve_forwards"],
        curve_dfs=raw["curve_dfs"],
        K_grid=raw["K_grid"],
        T_grid=raw["T_grid"],
        sigma_loc=raw["sigma_loc"],
        slices=tuple(slices),
    )


@dataclass(frozen=True)
class Leverage:
    K: List[float]
    T: List[float]
    flat: List[float]
    clamped_mass: float

    def matrix(self) -> np.ndarray:
        return np.array(self.flat).reshape(len(self.K), len(self.T))

    def __call__(self, S: np.ndarray, t: float) -> np.ndarray:
        """L(S, t): linear in S, the column of the step that holds t."""
        j = int(np.searchsorted(self.T, t, side="left"))
        j = min(max(j - 1, 0), len(self.T) - 1)
        return np.maximum(np.interp(S, self.K, self.matrix()[:, j]), 1e-4)


def calibrate_leverage(m: Market, **over) -> Leverage:
    """Production's calibration (stochastic_vol._calibrate), or a variant."""
    stride = over.pop("stride", sv.SLV_PDE_SPOT_STRIDE)
    settings = dict(
        steps_per_year=sv.SLV_PDE_STEPS_PER_YEAR,
        x_intervals=sv.SLV_PDE_X_INTERVALS,
        x_concentration=sv.SLV_PDE_X_CONCENTRATION,
        corrector_iterations=sv.SLV_PDE_CORRECTOR_ITERATIONS,
    )
    settings.update(over)
    lev = qm.calibrate_slv_leverage_pde(
        m.spot,
        m.rate,
        m.dividend,
        m.heston,
        m.K_grid,
        m.T_grid,
        m.sigma_loc,
        **settings,
        **m.curve(),
    )
    lev = sv.keep_every_nth_spot(lev, stride)
    return Leverage(
        list(lev["K_grid"]),
        list(lev["T_grid"]),
        list(lev["leverage_flat"]),
        float(lev["clamped_mass"]),
    )


@dataclass(frozen=True)
class Terms:
    """A library autocall struck on the valuation date: the site's script,
    its dates replaced."""

    template: str
    dates: Tuple[date, ...]
    params: Tuple[Tuple[str, float], ...] = ()

    def script(self, terms: Dict[str, float] | None = None) -> str:
        body = [
            line
            for line in (LIBRARY / f"{self.template}.qms").read_text().splitlines()
            if not line.startswith("#")
        ]
        text = "\n".join(body)
        for name, value in {**dict(self.params), **(terms or {})}.items():
            lines = text.splitlines()
            hit = [i for i, s in enumerate(lines) if s.strip().startswith(f"{name} =")]
            assert len(hit) == 1, name
            lines[hit[0]] = f"    {name} = {value!r}"
            text = "\n".join(lines)
        written = []
        for line in text.splitlines():
            if line[:1].isdigit():
                written += line.split()
        new = [VALUATION, *self.dates]
        assert len(written) == len(new)
        for old, d in zip(written, new):
            text = text.replace(old, f"@{d.isoformat()[::-1]}@", 1)
        for d in new:
            text = text.replace(f"@{d.isoformat()[::-1]}@", d.isoformat())
        return text

    def times(self) -> List[float]:
        return [(d - VALUATION).days / 365.0 for d in self.dates]


#: The dates of the library's templates, counted from the valuation date
#: (the business day after when an anniversary is not one).
ATHENA = Terms(
    "athena-autocall", (date(2027, 12, 6), date(2028, 12, 4), date(2029, 12, 4))
)
PHOENIX = Terms(
    "phoenix-autocall",
    (date(2027, 6, 4), date(2027, 12, 6), date(2028, 6, 5), date(2028, 12, 4)),
)


def plain_phoenix() -> str:
    """The phoenix as its term sheet reads, one comparison per level: for a
    model that does not condition its steps (rough Bergomi)."""
    lines = [
        VALUATION.isoformat(),
        "    s0 = spot()",
        "    alive = 1",
        "    miss = 0",
        "  ".join(d.isoformat() for d in PHOENIX.dates[:-1]),
        "    if spot() >= s0 then",
        "        pays alive * 1000 * (1 + 0.05 * (miss + 1))",
        "        alive = 0",
        "    endIf",
        "    if spot() >= 0.7 * s0 then",
        "        pays alive * 1000 * 0.05 * (miss + 1)",
        "        miss = 0",
        "    else",
        "        miss = miss + 1",
        "    endIf",
        PHOENIX.dates[-1].isoformat(),
        "    if spot() >= 0.7 * s0 then",
        "        pays alive * 1000 * (1 + 0.05 * (miss + 1))",
        "    else",
        "        if spot() < 0.6 * s0 then pays alive * 1000 * spot() / s0"
        " else pays alive * 1000 endIf",
        "    endIf",
    ]
    return "\n".join(lines) + "\n"


def price(
    m: Market,
    script: str,
    model: str,
    leverage: Leverage | None = None,
    paths: int = 2**18,
    seed: int = 1,
    steps: int = sv.SLV_STEPS_PER_YEAR,
    **over,
) -> Dict:
    """The library's Monte Carlo, called as pricing_service calls it for a
    price run: QE variance, randomised Sobol, the market's forward curve."""
    grids: Dict = {}
    if model == "local_vol":
        grids = dict(K_grid=m.K_grid, T_grid=m.T_grid, sigma_loc_flat=m.sigma_loc)
    if model == "slv":
        assert leverage is not None
        grids = dict(K_grid=leverage.K, T_grid=leverage.T, leverage_flat=leverage.flat)
    settings = dict(
        n_paths=paths,
        seed=seed,
        sampler="sobol",
        rng="philox",
        steps_per_year=steps,
        heston=m.heston if model in ("heston", "slv") else {},
        variance_scheme="qe" if model in ("heston", "slv") else "euler",
        historical_fixings={VALUATION.isoformat(): [m.spot]},
        past_rights_unexercised=True,
        terms_as_parameters=True,
        **m.curve(),
        **grids,
    )
    settings.update(over)
    vol = settings.pop("vol", 0.0)
    return qm.price_script(
        script,
        m.spot,
        m.rate,
        m.dividend,
        vol,
        VALUATION.isoformat(),
        model=model,
        **settings,
    )
