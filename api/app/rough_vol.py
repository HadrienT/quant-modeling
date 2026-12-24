"""Rough Bergomi calibration on the stored market surface (etc/roadmap.md §1c).

From what market_snapshot.local_vol_market built out of the database (never a
live source): the SVI slices the Dupire grid is made of (surface_slices).

- ξ0(t) = E[V_t], the forward variance curve, is the market's: the
  variance-swap total variance of each slice, w_VS(T) = −2 E[ln(S_T / F)],
  replicated from the whole SVI smile by out-of-the-money options (Carr &
  Madan 1998), differenced in T. It is not fitted. The at-the-money variance
  would not do: with a negative skew the variance swap sits well above it,
  and a model on the ATM curve comes out a vol point low everywhere
  (measured on SPY).
- (H, η, ρ) are fitted by Levenberg-Marquardt to implied vols read off the
  same slices at standardised moneynesses (the Heston targets' grid), over
  the short end where roughness shows: maturities from MIN_TTM to MAX_TTM.
  Every objective call prices the whole surface by Monte-Carlo on the same
  paths (C++ market/rough_bergomi_calibration.hpp): the fit is deterministic
  for a snapshot, and its Monte-Carlo error is reported per quote.

A fit above MAX_IV_RMSE of implied-vol RMSE, or with a parameter on a bound
of its box, is refused (issue #146), stored or new, as Heston's is (#189).

One calibration per (ticker, snapshot, rate), cached in process and stored
(storage.py) under a digest of everything it reads, like stochastic_vol.py.
"""

from __future__ import annotations

import math
import time
from dataclasses import dataclass
from datetime import date
from typing import List, Optional, Tuple

import quantmodeling as qm

from . import calibration_store, cancellation
from .keyed_cache import KeyedCache
from .market_snapshot import LocalVolMarket
from .telemetry import tracer
from .util import norm_cdf

#: Maturities the fit sees: one week to six months.
MIN_TTM = 0.02
MAX_TTM = 0.5
#: Moneynesses per maturity, in standard deviations of the ATM vol.
Z_POINTS = (-2.0, -1.5, -1.0, -0.5, 0.0, 0.5, 1.0)
#: Monte-Carlo of each objective call: paths (antithetic pairs count two),
#: hybrid-scheme steps a year, and a fixed seed (a snapshot always gives the
#: same fit, so a replay reproduces a price).
N_PATHS = 20_000
STEPS_PER_YEAR = 400
SEED = 1
METHOD = 1
PREFIX = "calibrations/rough-bergomi"
#: Largest implied-vol RMSE of a rough Bergomi fit that is used: Heston's
#: limit (stochastic_vol.MAX_IV_RMSE, 4 vol points, issue #189), for want of
#: a history of rough Bergomi fits to set one from. Production stores two,
#: both SPY: 0.50 vol points (worst 1.48) on 49 points over 7 maturities on
#: the 2026-11-13 snapshot, 0.79 (worst 1.81) on 21 over 3 on 2026-11-24
#: (read on 2026-12-13, issue #146). Both sit well below Heston's healthy
#: group (0.9 to 2.8), so the same line does not refuse a fit that reprices
#: its surface; the Monte-Carlo resolution of a fit (mc_vol_error, about a
#: quarter of a vol point) is an order below it.
MAX_IV_RMSE = 0.04
#: The box calibrate_rough_bergomi fits (H, eta, rho) in, as
#: src/market/rough_bergomi_calibration.cpp sets it (lower_bounds /
#: upper_bounds). Its Levenberg-Marquardt clamps every step to the box, so a
#: parameter that ends on a bound is where the clamp stopped it, not a
#: minimum: the surface asked for a value outside the model's range (the
#: 2026-10-02 SPY fit of issue #146: H = 0.02 and rho = +0.2, both bounds).
PARAM_BOUNDS = {"H": (0.02, 0.45), "eta": (0.2, 5.0), "rho": (-0.99, 0.2)}
#: A parameter within this share of its range of a bound is on it.
BOUND_TOLERANCE = 1e-6


class RoughCalibrationUnavailable(RuntimeError):
    """The surface does not support a rough Bergomi calibration."""


class RoughCalibrationRefused(RoughCalibrationUnavailable):
    """The same, and it will not for as long as the surface and the settings
    are these: the only failure the process cache keeps (issue #846)."""


@dataclass(frozen=True)
class RoughVol:
    ticker: str
    snapshot: date
    H: float
    eta: float
    rho: float
    xi_times: Tuple[float, ...]
    xi_values: Tuple[float, ...]
    #: Forward variances floored (calendar arbitrage in the ATM vols).
    xi_floored: int
    iv_rmse: float
    iv_worst: float
    n_quotes: int
    n_maturities: int
    #: Largest Monte-Carlo error of a model vol: the resolution of the fit.
    mc_vol_error: float
    seconds: float


def _w(sl: dict, k: float) -> float:
    x = k - sl["m"]
    return sl["a"] + sl["b"] * (sl["rho"] * x + math.sqrt(x * x + sl["sigma"] ** 2))


def _black_otm(k: float, w: float) -> float:
    """Forward-normalised Black price of the out-of-the-money option at
    log-moneyness k, total variance w (F = 1, no discounting)."""
    sd = math.sqrt(w)
    d1 = -k / sd + 0.5 * sd
    d2 = d1 - sd
    if k >= 0.0:
        return norm_cdf(d1) - math.exp(k) * norm_cdf(d2)
    return math.exp(k) * norm_cdf(-d2) - norm_cdf(-d1)


def variance_swap_total_variance(sl: dict) -> float:
    """w_VS(T) = 2 ∫ OTM(K) / K² dK over the slice's smile, in k = ln K/F:
    2 ∫ OTM(k) e^{-k} dk, Simpson on ±8 ATM standard deviations (the
    integrand is negligible beyond). n is even, so the kink at k = 0, where
    OTM switches from put to call, is a node and each side stays O(h^4)."""
    sd = math.sqrt(max(_w(sl, 0.0), 1e-12))
    lo, hi, n = -8.0 * sd, 8.0 * sd, 4000
    h = (hi - lo) / n
    total = 0.0
    for i in range(n + 1):
        k = lo + i * h
        w = _w(sl, k)
        f = _black_otm(k, w) * math.exp(-k) if w > 0.0 else 0.0
        total += f * (1.0 if i in (0, n) else (4.0 if i % 2 else 2.0))
    return 2.0 * total * h / 3.0


def targets(
    market: LocalVolMarket,
) -> Tuple[List[Tuple[float, float, float]], List[float], List[float]]:
    """(targets [(T, k, vol)], maturities, variance-swap total variances):
    the slices from the first up to MAX_TTM feed ξ0; those from MIN_TTM on
    are targets, only where each slice was quoted (#97)."""
    out: List[Tuple[float, float, float]] = []
    atm_t: List[float] = []
    atm_w: List[float] = []
    # The Dupire grid's slices only (in_surface, #119): one surface for
    # every model.
    kept = [s for s in market.svi_slices if s.get("in_surface", True)]
    for sl in sorted(kept, key=lambda s: s["ttm"]):
        T = float(sl["ttm"])
        if T > MAX_TTM:
            break
        w0 = _w(sl, 0.0)
        if not w0 > 0.0:
            continue
        atm_t.append(T)
        atm_w.append(variance_swap_total_variance(sl))
        if T < MIN_TTM:
            continue
        sigma_atm = math.sqrt(w0 / T)
        quoted = [q[0] for q in (sl.get("quotes") or [])]
        k_lo, k_hi = (min(quoted), max(quoted)) if quoted else (-math.inf, math.inf)
        for z in Z_POINTS:
            k = z * sigma_atm * math.sqrt(T)
            if k_lo <= k <= k_hi:
                w = _w(sl, k)
                if w > 0.0:
                    out.append((T, k, math.sqrt(w / T)))
    return out, atm_t, atm_w


def _at_bounds(rv: RoughVol) -> List[str]:
    """The fitted parameters that ended on a bound of the box, as text."""
    out: List[str] = []
    for name, (lo, hi) in PARAM_BOUNDS.items():
        value = float(getattr(rv, name))
        tol = BOUND_TOLERANCE * (hi - lo)
        if value <= lo + tol:
            out.append(f"{name} = {value:g} at its floor {lo:g}")
        elif value >= hi - tol:
            out.append(f"{name} = {value:g} at its cap {hi:g}")
    return out


def _refuse_poor_fit(rv: RoughVol) -> None:
    """A fit that does not reprice its surface, or whose parameters the
    box stopped, is not a calibration of this market (issue #146, as
    stochastic_vol does for Heston since #189)."""
    where = (
        f"the rough Bergomi fit to the {rv.ticker} surface of "
        f"{rv.snapshot.isoformat()}"
    )
    if not rv.iv_rmse <= MAX_IV_RMSE:
        raise RoughCalibrationRefused(
            f"{where} does not reprice it: implied-vol RMSE of "
            f"{rv.iv_rmse * 100:.1f} vol points (worst point "
            f"{rv.iv_worst * 100:.1f}) over {rv.n_quotes} points on "
            f"{rv.n_maturities} maturities, above the {MAX_IV_RMSE * 100:g} accepted"
        )
    bounds = _at_bounds(rv)
    if bounds:
        raise RoughCalibrationRefused(
            f"{where} ended on the bounds of its parameters ({'; '.join(bounds)}): "
            "the surface asks for values outside the model's range"
        )


def _calibrate(market: LocalVolMarket) -> RoughVol:
    start = time.perf_counter()
    tgt, atm_t, atm_w = targets(market)
    if len({t for t, _, _ in tgt}) < 2:
        raise RoughCalibrationUnavailable(
            f"the {market.ticker} surface of {market.valuation_date.isoformat()} has "
            f"fewer than two maturities between {MIN_TTM:g} and {MAX_TTM:g} years: not "
            "enough short-dated term structure to fit rough Bergomi"
        )
    # Not cancellation.stoppable(): this fit takes 17 to 24 s on two cores
    # against the route's 20 s, and no warm-up runs it. Stopped, it would never
    # end and the model could not be priced at all; it ends a few seconds after
    # the 408 instead, and the next request finds it stored (issue #846).
    fit = qm.calibrate_rough_bergomi(
        tgt,
        atm_t,
        atm_w,
        n_paths=N_PATHS,
        steps_per_year=STEPS_PER_YEAR,
        seed=SEED,
    )
    errors = [e for e in fit["model_vol_errors"] if e is not None and math.isfinite(e)]
    return RoughVol(
        ticker=market.ticker,
        snapshot=market.valuation_date,
        H=float(fit["H"]),
        eta=float(fit["eta"]),
        rho=float(fit["rho"]),
        xi_times=tuple(fit["xi_times"]),
        xi_values=tuple(fit["xi_values"]),
        xi_floored=int(fit["xi_floored"]),
        iv_rmse=float(fit["iv_rmse"]),
        iv_worst=float(fit["iv_worst"]),
        n_quotes=int(fit["n_quotes"]),
        n_maturities=len({t for t, _, _ in tgt}),
        mc_vol_error=max(errors) if errors else 0.0,
        seconds=time.perf_counter() - start,
    )


_cache: KeyedCache[RoughVol] = KeyedCache(16)


def store_key(market: LocalVolMarket) -> str:
    return calibration_store.digest(
        {
            "method": METHOD,
            "paths": N_PATHS,
            "steps": STEPS_PER_YEAR,
            "seed": SEED,
            "ticker": market.ticker,
            "snapshot": market.valuation_date.isoformat(),
            "slices": market.svi_slices,
        }
    )


_TUPLE_FIELDS = ("xi_times", "xi_values")


def _load(key: str) -> Optional[RoughVol]:
    return calibration_store.load(f"{PREFIX}/{key}", RoughVol, _TUPLE_FIELDS)


def _save(key: str, rv: RoughVol) -> None:
    calibration_store.save(f"{PREFIX}/{key}", rv, _TUPLE_FIELDS, "rough Bergomi")


def calibrate(market: LocalVolMarket) -> RoughVol:
    """Rough Bergomi for this market surface: from the process cache, else
    the store, else calibrated (and stored)."""
    key = store_key(market)

    def compute() -> RoughVol:
        stored = _load(key)
        if stored is not None:
            # A fit stored before the rule existed is refused like a new one.
            _refuse_poor_fit(stored)
            return stored
        with tracer.start_as_current_span(
            "calibration.rough_bergomi",
            attributes={"qm.valuation_date": str(market.valuation_date)},
        ):
            try:
                result = _calibrate(market)
            except (RuntimeError, ValueError) as exc:
                if isinstance(exc, RoughCalibrationUnavailable):
                    raise
                if isinstance(exc, qm.InvalidInput):
                    raise RoughCalibrationRefused(str(exc)) from exc
                raise RoughCalibrationUnavailable(str(exc)) from exc
        # A refused fit is not stored: the refusal is not a calibration.
        _refuse_poor_fit(result)
        _save(key, result)
        return result

    with cancellation.calibrating(
        f"rough Bergomi to the {market.ticker} surface", stops=False
    ):
        return _cache.get(key, compute, refusals=(RoughCalibrationRefused,))


__all__ = [
    "MAX_IV_RMSE",
    "PARAM_BOUNDS",
    "RoughCalibrationRefused",
    "RoughCalibrationUnavailable",
    "RoughVol",
    "calibrate",
    "targets",
]
