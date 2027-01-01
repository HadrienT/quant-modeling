"""Models with jumps on the stored market surface: Bates, Merton and Kou
(blueprint/wp/43-jumps.md).

From what market_snapshot.local_vol_market built out of the database (never a
live source): the implied vols Heston is fitted to (stochastic_vol.
heston_targets), down to shorter maturities, where the jumps show.

- Bates (1996) is Heston plus compound-Poisson log-normal jumps. It starts
  from the Heston fit of the same points, whose error is kept beside its own:
  the difference is what the jumps buy.
- Merton (1976) and Kou (2002) are one constant vol plus log-normal or
  double-exponential jumps. Their smile comes from the jumps alone and
  flattens with maturity, so a surface of several years is fitted about four
  times worse than by Bates (SPY 2026-12-04: 1.8 and 1.7 vol points against
  0.44).

The fit is C++ (market/jump_calibration.hpp): Levenberg-Marquardt on COS
prices, each jump parameter held near a published estimate by a small penalty.
Vanillas hardly settle how often the spot jumps: intensities from 0.05 to 4 a
year reprice SPY within a few hundredths of a vol point of each other, rare
large jumps against frequent small ones. PROFILE_INTENSITIES refits the others
with the intensity held, and the response shows those fits: a product whose
price moves between them has a price the vanillas do not give.

A fit above MAX_IV_RMSE is refused, stored or new, as Heston's (#146). One
calibration per (model, snapshot), cached in process and stored under a digest
of everything it reads.
"""

from __future__ import annotations

import time
from dataclasses import dataclass
from datetime import date
from typing import Dict, List, Optional, Tuple

import quantmodeling as qm

from . import calibration_store, cancellation
from .keyed_cache import KeyedCache
from .market_snapshot import LocalVolMarket
from .stochastic_vol import HESTON_KEYS, MAX_IV_RMSE, forward_horizon, heston_targets
from .telemetry import tracer

#: The models, and their parameters in the C++'s order.
PARAMETERS = {
    "bates": (*HESTON_KEYS, "jump_intensity", "jump_mean", "jump_vol"),
    "merton": ("sigma", "jump_intensity", "jump_mean", "jump_vol"),
    "kou": ("sigma", "jump_intensity", "jump_prob_up", "jump_eta_up", "jump_eta_down"),
}
MODELS = tuple(PARAMETERS)
NAMES = {"bates": "Bates", "merton": "Merton", "kou": "Kou"}

#: One week, rough Bergomi's: a jump's smile is steepest at the short end.
MIN_TTM = 0.02
#: Jumps a year held for the profile: one in ten years to three a year.
PROFILE_INTENSITIES = (0.1, 0.3, 1.0, 3.0)
#: Several underlyings: the share of the rarest jumps that strike all at once
#: when the request does not say. Nothing in the market sets it: the middle, and
#: the response gives the price at both ends.
COMMON_SHARE = 0.5
METHOD = 1
PREFIX = "calibrations/jumps"


class JumpCalibrationUnavailable(RuntimeError):
    """The surface does not support a calibration with jumps."""


class JumpCalibrationRefused(JumpCalibrationUnavailable):
    """The same, and it will not for as long as the surface is this one: the
    only failure the process cache keeps (issue #846)."""


@dataclass(frozen=True)
class JumpFit:
    ticker: str
    snapshot: date
    model: str
    params: Dict[str, float]
    #: Exact implied-vol errors over the fitted points (0.01 = a vol point).
    iv_rmse: float
    iv_worst: float
    n_quotes: int
    n_maturities: int
    #: Bates: Heston's RMSE on the same points, without the jumps.
    heston_iv_rmse: Optional[float]
    #: [{"params": ..., "iv_rmse": ...}], one per PROFILE_INTENSITIES.
    profile: Tuple[Dict, ...]
    seconds: float


def targets(market: LocalVolMarket) -> Tuple[List[float], List[float], List[float]]:
    """(strikes, ttms, implied vols) the jumps are fitted to."""
    return heston_targets(market, MIN_TTM)


def _refuse_poor_fit(fit: JumpFit) -> None:
    if fit.iv_rmse <= MAX_IV_RMSE:
        return
    raise JumpCalibrationRefused(
        f"the {NAMES[fit.model]} fit to the {fit.ticker} surface of "
        f"{fit.snapshot.isoformat()} does not reprice it: implied-vol RMSE of "
        f"{fit.iv_rmse * 100:.1f} vol points (worst point "
        f"{fit.iv_worst * 100:.1f}) over {fit.n_quotes} points on "
        f"{fit.n_maturities} maturities, above the {MAX_IV_RMSE * 100:g} accepted"
    )


def _calibrate(market: LocalVolMarket, model: str) -> JumpFit:
    start = time.perf_counter()
    strikes, ttms, vols = targets(market)
    if len(set(ttms)) < 2:
        raise JumpCalibrationUnavailable(
            f"the {market.ticker} surface of {market.valuation_date.isoformat()} has "
            f"fewer than two maturities beyond {MIN_TTM:g} years with a market "
            f"forward: not enough term structure to fit {NAMES[model]}"
        )
    surface = (strikes, ttms, vols, market.spot, market.rate, market.dividend)
    heston = (
        cancellation.stoppable(qm.calibrate_heston, *surface)
        if model == "bates"
        else None
    )
    fit = cancellation.stoppable(
        qm.calibrate_jumps,
        model,
        *surface,
        heston={k: float(heston[k]) for k in HESTON_KEYS} if heston else {},
        profile_intensities=list(PROFILE_INTENSITIES),
    )
    return JumpFit(
        ticker=market.ticker,
        snapshot=market.valuation_date,
        model=model,
        params={k: float(fit["params"][k]) for k in PARAMETERS[model]},
        iv_rmse=float(fit["iv_rmse"]),
        iv_worst=float(fit["iv_worst"]),
        n_quotes=int(fit["n_quotes"]),
        n_maturities=int(fit["n_maturities"]),
        heston_iv_rmse=float(heston["iv_rmse"]) if heston else None,
        profile=tuple(
            {"params": dict(p["params"]), "iv_rmse": float(p["iv_rmse"])}
            for p in fit["profile"]
        ),
        seconds=time.perf_counter() - start,
    )


_cache: KeyedCache[JumpFit] = KeyedCache(16)
_TUPLE_FIELDS = ("profile",)


def store_key(market: LocalVolMarket, model: str) -> str:
    """Digest of everything the fit reads: the slices its targets come from and
    the last expiry they may reach. The flat rate and dividend are left out:
    the fit depends on ln(K / F) alone, as stochastic_vol.store_key explains
    (#719)."""
    return calibration_store.digest(
        {
            "method": METHOD,
            "model": model,
            "profile": PROFILE_INTENSITIES,
            "ticker": market.ticker,
            "snapshot": market.valuation_date.isoformat(),
            "slices": market.svi_slices,
            "horizon": forward_horizon(market),
        }
    )


def _load(key: str) -> Optional[JumpFit]:
    return calibration_store.load(f"{PREFIX}/{key}", JumpFit, _TUPLE_FIELDS)


def _save(key: str, fit: JumpFit) -> None:
    calibration_store.save(f"{PREFIX}/{key}", fit, _TUPLE_FIELDS, NAMES[fit.model])


def calibrate(market: LocalVolMarket, model: str) -> JumpFit:
    """`model` ('bates', 'merton', 'kou') for this market surface: from the
    process cache, else the store, else calibrated (and stored)."""
    key = store_key(market, model)

    def compute() -> JumpFit:
        stored = _load(key)
        if stored is not None:
            # A fit stored under a looser rule is refused like a new one.
            _refuse_poor_fit(stored)
            return stored
        with tracer.start_as_current_span(
            "calibration.jumps",
            attributes={
                "qm.model": model,
                "qm.valuation_date": str(market.valuation_date),
            },
        ):
            try:
                result = _calibrate(market, model)
            except (RuntimeError, ValueError) as exc:
                if isinstance(exc, JumpCalibrationUnavailable):
                    raise
                if isinstance(exc, qm.InvalidInput):
                    raise JumpCalibrationRefused(str(exc)) from exc
                raise JumpCalibrationUnavailable(str(exc)) from exc
        _refuse_poor_fit(result)
        _save(key, result)
        return result

    with cancellation.calibrating(f"{NAMES[model]} to the {market.ticker} surface"):
        return _cache.get(key, compute, refusals=(JumpCalibrationRefused,))


def feller(params: Dict[str, float]) -> Optional[bool]:
    """2 kappa theta > xi^2, None for a model without a variance process."""
    if "xi" not in params:
        return None
    return 2.0 * params["kappa"] * params["theta"] > params["xi"] ** 2


def engine_inputs(model: str, params: Dict[str, float]) -> Dict:
    """qm.price_script's arguments for these parameters: Bates's Heston part,
    or Merton's and Kou's diffusion vol, and the jumps."""
    return {
        "heston": {k: params[k] for k in HESTON_KEYS} if model == "bates" else {},
        "vol": params.get("sigma", 0.0),
        "jumps": {k: v for k, v in params.items() if k.startswith("jump_")},
    }


def scaled(params: Dict[str, float], scale: float) -> Dict[str, float]:
    """The parameters with every log-return scaled by `scale` (precision.py's
    vega bump): vols, jump sizes and vol of variance by it, variances by its
    square, Kou's rates (the inverse of a mean jump) by its inverse."""
    powers = {"v0": 2, "theta": 2, "xi": 1, "sigma": 1, "jump_mean": 1, "jump_vol": 1}
    powers |= {"jump_eta_up": -1, "jump_eta_down": -1}
    return {k: v * scale ** powers.get(k, 0) for k, v in params.items()}


def common_intensity(fits: List[JumpFit], share: float) -> float:
    """The common jumps a year, as MultiAssetBatesSimModel draws them."""
    return share * min(f.params["jump_intensity"] for f in fits)


__all__ = [
    "COMMON_SHARE",
    "JumpCalibrationRefused",
    "JumpCalibrationUnavailable",
    "JumpFit",
    "MODELS",
    "NAMES",
    "PARAMETERS",
    "PROFILE_INTENSITIES",
    "calibrate",
    "common_intensity",
    "engine_inputs",
    "feller",
    "scaled",
    "targets",
]
