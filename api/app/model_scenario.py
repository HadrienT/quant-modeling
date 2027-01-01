"""Model scenarios (issue #402): calibrated parameters edited by hand.

The calibration runs as usual, then the parameters a request's
`model_overrides` gives replace the fitted ones before pricing. What the
scenario costs against the market is a number: the quotes the model was
calibrated to are repriced under the calibrated parameters and under the
scenario's, with the calibration's own metric (Heston and rough Bergomi:
implied-vol errors on the surface points they are fitted to, as Bates,
Merton and Kou, on the same paths for rough Bergomi; the flat vol: its distance to those points;
Hull-White: ATM swaption normal-vol errors in bp). Correlations are
historical: no quote prices them, so a correlation scenario has no fit,
only a positive semi-definite check.

No override (or only empty blocks) leaves the pricing as it is: the
callers only come here when ModelOverrides.is_empty() is false.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence

import numpy as np
import quantmodeling as qm

from .schemas import ModelOverrides, ModelScenario, ScenarioFit, ScenarioParameter

#: The model each override block applies to.
_BLOCK_MODELS = {
    "heston": ("heston",),
    "bates": ("bates",),
    "merton": ("merton",),
    "kou": ("kou",),
    "rough_bergomi": ("rough_bergomi",),
    "hull_white": ("hull_white",),
    "flat_vol": ("black_scholes", "hull_white"),
}

#: Below this eigenvalue a correlation matrix is not positive semi-definite
#: (round-off on a valid matrix stays far smaller).
PSD_TOLERANCE = 1e-10

WARNING = {
    "code": "model_scenario",
    "severity": "warning",
    "message": "Model scenario: calibrated parameters replaced by hand. The "
    "price is not market-consistent; the repricing error of the market "
    "quotes under the edited parameters says how far it departs.",
}


@dataclass
class Single:
    """A single-underlying pricing's model inputs, before and after."""

    heston: Dict[str, float]
    rough_bergomi: Dict[str, float]
    vol: float
    hull_white: Dict[str, float]
    jumps: Dict[str, float] = field(default_factory=dict)
    scenario: Optional[ModelScenario] = None
    warnings: List[Dict] = field(default_factory=list)


def _check_blocks(given: Dict[str, Dict[str, float]], model: str) -> None:
    for block in given:
        if model not in _BLOCK_MODELS[block]:
            allowed = " or ".join(f"'{m}'" for m in _BLOCK_MODELS[block])
            raise ValueError(
                f"model_overrides.{block} applies to model {allowed}; this pricing "
                f"runs '{model}'"
            )


def _rmse(errors: Sequence[float]) -> tuple[Optional[float], float, int]:
    ok = [e for e in errors if e is not None and math.isfinite(e)]
    if not ok:
        return None, 0.0, 0
    return (
        math.sqrt(sum(e * e for e in ok) / len(ok)),
        max(abs(e) for e in ok),
        len(ok),
    )


def apply_single(
    overrides: ModelOverrides,
    model: str,
    market,
    sv,
    rv,
    vol: float,
    hw_params: Dict[str, float],
    hull_white_curve: Optional[str],
    jumps=None,
) -> Single:
    """The model inputs of a single-underlying pricing under the overrides,
    and the scenario that says what changed. `market` is the ticker's
    LocalVolMarket (None for typed inputs), `sv` / `rv` / `jumps` the Heston,
    rough Bergomi and jump (jump_models.JumpFit) calibrations when the model
    needs them."""
    given = overrides.given()
    if overrides.common_jump_share() is not None:
        raise ValueError(
            "model_overrides.common_jumps applies to model='bates' on several "
            "`underlyings`; this one prices a single ticker"
        )
    if overrides.correlation is not None:
        raise ValueError(
            "model_overrides.correlation applies to a script on several "
            "`underlyings`; this one prices a single ticker"
        )
    _check_blocks(given, model)
    out = Single(
        heston=dict(sv.heston) if sv is not None else {},
        rough_bergomi=(
            {"H": rv.H, "eta": rv.eta, "rho": rv.rho} if rv is not None else {}
        ),
        vol=vol,
        hull_white=dict(hw_params),
        jumps=dict(jumps.params) if jumps is not None else {},
    )
    params: List[ScenarioParameter] = []
    fit: Optional[ScenarioFit] = None
    feller: Optional[bool] = None

    if "heston" in given:
        calibrated = dict(out.heston)
        out.heston = {**calibrated, **given["heston"]}
        params += _listed("heston", given["heston"], calibrated)
        fit, feller = _heston_fit(market, calibrated, out.heston)
    if jumps is not None and model in given:
        out.jumps = {**jumps.params, **given[model]}
        params += _listed(model, given[model], jumps.params)
        fit, feller = _jump_fit(market, jumps, out.jumps)
    if "rough_bergomi" in given:
        calibrated = dict(out.rough_bergomi)
        out.rough_bergomi = {**calibrated, **given["rough_bergomi"]}
        params += _listed("rough_bergomi", given["rough_bergomi"], calibrated)
        fit = _rough_bergomi_fit(market, rv, out.rough_bergomi)
    if "hull_white" in given:
        if hull_white_curve != "sofr":
            raise ValueError(
                "model_overrides.hull_white edits the Hull-White calibrated to the "
                "traded swaptions (hull_white.curve='sofr'); on the "
                f"'{hull_white_curve}' curve mean_reversion and sigma are inputs "
                "already: set them in `hull_white`"
            )
        from .pricing_service import _sofr_market

        m = _sofr_market()  # cached: the one the pricing just read
        calibrated = {"mean_reversion": m.mean_reversion, "sigma": m.sigma}
        out.hull_white = {**out.hull_white, **given["hull_white"]}
        params += _listed("hull_white", given["hull_white"], calibrated)
        fit = _hull_white_fit(m, calibrated, out.hull_white)
    if "flat_vol" in given:
        if market is None:
            raise ValueError(
                "model_overrides.flat_vol replaces the implied vol read off a "
                "ticker's smile; with typed inputs the vol is `vol`"
            )
        params.append(
            ScenarioParameter(
                model="flat_vol", name="vol", calibrated=vol, value=overrides.flat_vol
            )
        )
        out.vol = overrides.flat_vol
        # Hull-White's equity vol and its rates fit both edited: the rates
        # fit is the one that measures a calibration departure in bp; the
        # flat vol's own fit is shown when it is the only block.
        if fit is None:
            fit = _flat_vol_fit(market, vol, out.vol)
    out.scenario = ModelScenario(parameters=params, fit=fit, feller=feller)
    out.warnings = [WARNING]
    return out


def _listed(model: str, given: Dict[str, float], calibrated: Dict[str, float]):
    return [
        ScenarioParameter(model=model, name=k, calibrated=calibrated.get(k), value=v)
        for k, v in given.items()
    ]


def _heston_fit(market, calibrated, scenario) -> tuple[ScenarioFit, bool]:
    from .stochastic_vol import heston_targets

    strikes, ttms, vols = heston_targets(market)

    def errors(p):
        return qm.heston_iv_errors(
            strikes, ttms, vols, market.spot, market.rate, market.dividend, p
        )

    before, after = errors(calibrated), errors(scenario)
    return (
        ScenarioFit(
            unit="vol",
            calibrated_rmse=before["iv_rmse"],
            calibrated_worst=before["iv_worst"],
            scenario_rmse=_finite(after["iv_rmse"]),
            scenario_worst=after["iv_worst"] if after["n_quotes"] else None,
            n_quotes=int(before["n_quotes"]),
            quotes=f"{len(strikes)} implied vols of the {market.ticker} surface "
            "Heston is calibrated to",
        ),
        bool(after["feller"]),
    )


def _jump_fit(market, jumps, scenario) -> tuple[ScenarioFit, Optional[bool]]:
    from . import jump_models

    surface = jump_models.targets(market)
    after = qm.jump_iv_errors(
        jumps.model, *surface, market.spot, market.rate, market.dividend, scenario
    )
    return (
        ScenarioFit(
            unit="vol",
            calibrated_rmse=jumps.iv_rmse,
            calibrated_worst=jumps.iv_worst,
            scenario_rmse=_finite(after["iv_rmse"]),
            scenario_worst=after["iv_worst"] if after["n_quotes"] else None,
            n_quotes=jumps.n_quotes,
            quotes=f"{len(surface[0])} implied vols of the {market.ticker} surface "
            f"{jump_models.NAMES[jumps.model]} is calibrated to",
        ),
        jump_models.feller(scenario),
    )


def _rough_bergomi_fit(market, rv, scenario) -> ScenarioFit:
    from . import rough_vol

    tgt, _, _ = rough_vol.targets(market)
    after = qm.rough_bergomi_iv_errors(
        tgt,
        list(rv.xi_times),
        list(rv.xi_values),
        scenario["H"],
        scenario["eta"],
        scenario["rho"],
        n_paths=rough_vol.N_PATHS,
        steps_per_year=rough_vol.STEPS_PER_YEAR,
        seed=rough_vol.SEED,
    )
    # The calibration's own errors: the same targets, paths and forward
    # variance, so evaluating them again would give the same numbers.
    return ScenarioFit(
        unit="vol",
        calibrated_rmse=rv.iv_rmse,
        calibrated_worst=rv.iv_worst,
        scenario_rmse=_finite(after["iv_rmse"]),
        scenario_worst=after["iv_worst"] if after["n_quotes"] else None,
        n_quotes=rv.n_quotes,
        quotes=f"{len(tgt)} short-dated implied vols of the {market.ticker} "
        "surface rough Bergomi is calibrated to, on its calibration paths",
    )


def _hull_white_fit(m, calibrated, scenario) -> ScenarioFit:
    quotes = [(x, t, v) for x, t, v, _ in m.vols]

    def errors(p):
        return qm.hull_white_vol_errors(
            list(m.times),
            list(m.dfs),
            list(m.times),
            list(m.dfs),
            quotes,
            p["mean_reversion"],
            p["sigma"],
            1,
            1,
        )

    before, after = errors(calibrated), errors(scenario)
    return ScenarioFit(
        unit="bp",
        calibrated_rmse=before["rmse_bp"],
        calibrated_worst=before["worst_bp"],
        scenario_rmse=_finite(after["rmse_bp"]),
        scenario_worst=after["worst_bp"] if after["n_quotes"] else None,
        n_quotes=int(before["n_quotes"]),
        quotes=f"{len(quotes)} ATM swaption normal vols of the {m.label}",
    )


def _flat_vol_fit(market, calibrated: float, scenario: float) -> ScenarioFit:
    from .stochastic_vol import heston_targets

    _, _, vols = heston_targets(market)
    rmse0, worst0, n = _rmse([calibrated - v for v in vols])
    rmse1, worst1, _ = _rmse([scenario - v for v in vols])
    return ScenarioFit(
        unit="vol",
        calibrated_rmse=rmse0 or 0.0,
        calibrated_worst=worst0,
        scenario_rmse=rmse1,
        scenario_worst=worst1 if n else None,
        n_quotes=n,
        quotes=f"{len(vols)} implied vols of the {market.ticker} surface: the "
        "distance of a flat vol to the smile",
    )


def _finite(x) -> Optional[float]:
    return float(x) if x is not None and math.isfinite(x) else None


# ── Several underlyings: the correlation ─────────────────────────────────────


def check_correlation(matrix: List[List[float]], n: int) -> np.ndarray:
    """A correlation matrix as a scenario may set one: n x n, symmetric,
    unit diagonal, entries in [-1, 1], positive semi-definite. Anything else
    is rejected with what is wrong -- never projected onto the nearest
    valid matrix, which would price a scenario nobody asked for."""
    c = np.asarray(matrix, dtype=float)
    if c.shape != (n, n):
        raise ValueError(
            f"model_overrides.correlation must be {n} x {n} (one row per "
            f"underlying), got {'x'.join(map(str, c.shape))}"
        )
    if not np.all(np.isfinite(c)):
        raise ValueError("model_overrides.correlation has a non-finite entry")
    if not np.allclose(np.diag(c), 1.0, atol=1e-12):
        raise ValueError("model_overrides.correlation needs a unit diagonal")
    if not np.allclose(c, c.T, atol=1e-12):
        raise ValueError("model_overrides.correlation must be symmetric")
    if np.any(np.abs(c) > 1.0):
        raise ValueError("model_overrides.correlation entries must lie in [-1, 1]")
    lowest = float(np.linalg.eigvalsh(c).min())
    if lowest < -PSD_TOLERANCE:
        raise ValueError(
            "model_overrides.correlation is not positive semi-definite (smallest "
            f"eigenvalue {lowest:.4g}): no set of assets can have these "
            "correlations together. Rejected, not projected: lower the "
            "inconsistent pairs"
        )
    return c


def apply_correlation(
    overrides: ModelOverrides, historical: List[List[float]], quanto: bool
) -> tuple[List[List[float]], ModelScenario]:
    """A multi-asset pricing's correlation under the overrides."""
    given = overrides.given()
    if given:
        raise ValueError(
            f"model_overrides.{next(iter(given))} applies to a single-ticker "
            "pricing; a script on several underlyings takes only "
            "model_overrides.correlation and model_overrides.common_jumps"
        )
    n = len(historical)
    c = check_correlation(overrides.correlation, n)
    if quanto:
        raise ValueError(
            "model_overrides.correlation: an underlying is an exchange rate or is "
            "listed in another currency, and its quanto drift reads the "
            "historical correlation; a correlation scenario is not offered there"
        )
    params = [
        ScenarioParameter(
            model="correlation",
            name=f"rho({i},{j})",
            calibrated=historical[i][j],
            value=float(c[i, j]),
        )
        for i in range(n)
        for j in range(i + 1, n)
    ]
    return c.tolist(), ModelScenario(parameters=params, fit=None)
