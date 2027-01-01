"""Stochastic-volatility calibration on the stored market surface: Heston,
then the stochastic-local-vol leverage on top of it.

Both start from what market_snapshot.local_vol_market has already built from
the database (never a live source): the SVI slices fitted to the stored
option chain and the Dupire grid derived from them.

1. Heston (v0, kappa, theta, xi, rho) is fitted to the SVI surface, read at a
   fixed set of standardised moneynesses per maturity (C++
   market/heston_calibration.hpp: Levenberg-Marquardt on COS prices,
   vega-scaled). Fitting the smoothed surface rather than the raw quotes is
   the usual desk practice: the quotes have already been cleaned and made
   arbitrage-free once, and the fit sees the same surface local vol does.
   Maturities under MIN_TTM are left out: five parameters cannot follow the
   steepest short-dated skew, and the leverage below reprices it anyway.
   Under chain_iv, so are the slices past the last expiry with a market
   forward (forward_horizon, issue #671), where the forward would be the
   last carry held flat. The response says so (horizon_warning). SPY's
   surface is ^SPX's quotes carried onto SPY's forwards, and ^SPX lists
   expiries (3 and 4 years) past SPY's last listed one (2.1 years): SPY's
   curve is continued on ^SPX's forwards (market_snapshot.market_expiries,
   #684) so that a product past 2.1 years steps on them, but the fit stays
   on SPY's listed expiries (the maintainer's choice of 2026-12-16: fitted
   to four years, kappa 3.89 -> 3.41 and the fit's RMSE 0.446 -> 0.552 on
   2026-12-14). The fit itself does not read the forward (the targets are
   in ln(K/F) on the flat carry, and the carried quotes keep their k).
2. The SLV leverage L(K, T) is calibrated by the forward Fokker-Planck PDE
   so that the Heston dynamics times L reproduce the Dupire grid's marginals
   (C++ market/slv_calibration.hpp, calibrate_slv_leverage_pde; WP 33 P4).
   It replaced the particle method on 2026-12-15 (#454): deterministic, no
   seed, and the smaller bias (benchmarks/results/2026-12-15-454-slv-
   particle-sweep.md).

One calibration per (ticker, snapshot, rate): the snapshot fixes every input.
It costs a few seconds, so it is cached in process and stored (storage.py),
keyed by a digest of everything it reads -- a restart does not recalibrate,
and a changed surface or method never serves an old result. The rates a
ticker was calibrated at are remembered, for calibration_warmup.py to
calibrate the next snapshot before anyone asks.
"""

from __future__ import annotations

import logging
import math
import threading
import time
from dataclasses import dataclass
from datetime import date, timedelta
from typing import Dict, List, Optional, Tuple

import quantmodeling as qm

from . import calibration_store, cancellation
from .keyed_cache import KeyedCache
from .logging_utils import LOGGER_NAME
from .market_snapshot import LocalVolMarket, surface_slices
from .storage import get_storage
from .telemetry import tracer

#: Shortest maturity the Heston fit sees (about 18 days).
MIN_TTM = 0.05
#: A slice this close past the last expiry with a market forward is on it
#: (hybrid_carry's slack: half a day, an AM against a PM settlement).
HORIZON_SLACK = 0.5 / 365.0
#: Moneynesses per maturity, in standard deviations of the ATM vol:
#: k = z * sigma_atm * sqrt(T), the range listed equity chains quote densely
#: (further on the put side, where equity skew lives).
Z_POINTS = (-2.0, -1.5, -1.0, -0.5, 0.0, 0.5, 1.0, 1.5)
#: Time steps a year of the leverage's forward Fokker-Planck PDE (#454), on
#: its square-root time change. Measured on 2026-12-15 against the particles
#: (benchmarks/results/2026-12-15-454-slv-particle-sweep.md, SLV minus the
#: exact Heston price, % of it, and SPY's vanillas of 2026-12-04 in
#: implied-vol bp rms): at 200 a year the up-and-out sits at +0.10 % where
#: 50,000 particles leave -0.28 % +- 0.23 between seeds (-0.48 % at a
#: million), the vanillas beyond six months at 1.6-1.7 bp (particles 4.7 and
#: 7.6 on one seed), with no seed at all. The PDE's default, 80 a year, left
#: the up-and-out at +0.68 %. 3.6 s on one CPU thread for SPY's four years,
#: once per surface (cached and stored below).
SLV_PDE_STEPS_PER_YEAR = 200
#: Spot cells of the PDE, and the stride its leverage is kept at (#652). The
#: spot grid is sized on the surface's whole horizon (six standard deviations
#: of four years on SPY), so at 200 cells a one-month density spans about
#: four of them and E[v | S] near the spot is read too coarsely: the
#: one-month at-the-money call came out 19 to 29 implied-vol bp above local
#: vol on SPY's 2026-12-04 surface and 11 to 16 on 2026-12-14's. 400 cells
#: bring it to 9 to 14 and 3 to 5; the rms over 15 options of 19 to 60 days
#: goes from 16.7 to 9.3 bp and 12.0 to 4.3 (particles: 10.9 and 5.1), with
#: no change beyond three months. The 400-cell grid nests the 200-cell one,
#: so the leverage is kept on every second node: SLV prices read a grid of
#: the same size as at 200 cells (keeping all 401 nodes made a one-year call
#: 45 % slower) and the calibration costs 4.7 s instead of 2.3.
SLV_PDE_X_INTERVALS = 400
SLV_PDE_SPOT_STRIDE = 2
#: Concentration of the PDE's spot grid around the spot (#662, #645). The
#: grid's sinh stretch is sized on the four-year horizon, so a one-month
#: density spans few cells and the coarse grid flattens the short-end
#: leverage's peak; the 400-cell grid's good at-the-money figures came from
#: two errors cancelling. At 0.5, z = +0.5 on SPY goes from -17.7 / -19.1 /
#: -15.5 / -10.7 to -15.0 / -16.1 / -12.8 / -8.6 implied-vol bp
#: (T = 0.052 / 0.066 / 0.085 / 0.114), the long end and the cost unchanged.
#: Finer spot grids (cells or concentration) used to break the long end
#: (#678); the calibration now splits the steps they make too long for its
#: explicit leverage (max_diffusion_number), so they stay stable at a cost in
#: steps growing as 1 / dx^2. On this grid SPY and NVDA stay under the bound
#: (no split, 2026-12-16); a steeper surface may be split, and slower.
SLV_PDE_X_CONCENTRATION = 0.5
#: Corrector passes of the PDE's leverage (#694). A step's leverage read off
#: the density at the step's start lags it by half a step: first order in
#: the step, -0.27 % at 3 m ATM on this grid under NVDA's Heston (xi 4) and
#: a flat surface, where SLV is Black-Scholes. One pass re-reads it from the
#: density averaged over the step, second order: -0.003 % at 3 m. Against
#: the converged local vol (backward 2D PDE on the leverage, no Monte Carlo
#: step), 3 m / 6 m / 1 y ATM: NVDA 2026-11-20 -0.35 / -0.23 / -0.12 % to
#: -0.06 / -0.02 / -0.004 %; SPY 2026-12-04 within 0.03 % either way, its
#: 3 m 110 % call -0.90 to -0.26 %. Two solves a step: SPY's 4 y from 7.7 s
#: to 14.7 s, NVDA's 2.2 y from 3.2 s to 6.4 s (loaded server, 2026-12-16).
#: At the 1/504 pricing step the lag had partly cancelled the SLV Monte
#: Carlo's own step bias (#672): NVDA's 3 m ATM goes from -0.11 % to +0.18 %
#: of the converged local vol, a bias that is the step's, not the leverage's.
SLV_PDE_CORRECTOR_ITERATIONS = 1
#: The step every SLV price runs on (pricing_service, portfolio_models). The
#: PDE's leverage is a staircase in time that any step reads; the
#: measurements above priced at 1/504, the step the particle calibration
#: needed (its leverage was the fixed point of its own scheme, #432), and
#: the step is kept: a coarser one is a separate measurement.
SLV_STEPS_PER_YEAR = 504
_CACHE_SIZE = 16
#: Bumped whenever the calibration changes (targets, fit, leverage), so a
#: stored result of the previous method is never served.
# 2: E[v|S] of the floored variance (#113); 3: the pricing step (#432);
# 4: Muguruza's estimator at 1/504 (#432); 5: Tikhonov tau 0.5 (#432 lot 4);
# 6: the forward Fokker-Planck PDE in place of the particles (#454);
# 7: the PDE's spot grid concentrated at 0.5 (#662);
# 8: no target past the last expiry with a market forward (#671);
# 9: the PDE's v grid covering the variance's tail at a large vol of vol (#681);
# 10: the PDE leverage's corrector pass (#694);
# 11: SPY's curve continued on ^SPX's forwards past its last listed expiry (#684);
# 12: the PDE's steps land on the local vol's jumps in time (#693)
METHOD = 12
PREFIX = "calibrations/stochastic-vol"
RATES_PREFIX = "calibrations/stochastic-vol-rates"
#: The most recent rates remembered per ticker for the warm-up.
REMEMBERED_RATES = 3

HESTON_KEYS = ("v0", "kappa", "theta", "xi", "rho")
#: Largest implied-vol RMSE of a Heston fit that is used (4 vol points).
#: Above it the model does not reprice the surface it was fitted to, and a
#: price under it, or under the leverage built on it, is not a price of this
#: market. The stored fits of SPY and AAPL fall in two groups with nothing in
#: between: 0.9 to 2.8 vol points on 32 points or more, and 5.2 to 20 on 27
#: points or fewer over two to four maturities, parameters on their bounds
#: (issue #146).
MAX_IV_RMSE = 0.04


#: Largest share of the probability mass held at the leverage's floor or cap
#: that is priced on (issue #881). There L is not sigma_loc / sqrt(E[v|S]) but
#: the bound, so the model no longer gives the surface's vanillas back.
#: Measured on SPY 2026-12-04 with the vol of vol raised and the rest as
#: fitted, the three-year at-the-money put on the calibrated leverage: 3 bp of
#: vol off at most with 0.4 % of the mass there, 16 to 20 bp with 0.9 %, 73 bp
#: with 1.5 to 1.8 %, 200 bp with 3.1 %. The mass is that of the calibration's
#: own grid: a coarser one holds far more of it at the cap.
MAX_CLAMPED_MASS = 0.005


class CalibrationUnavailable(RuntimeError):
    """The surface does not support a stochastic-vol calibration."""


class CalibrationRefused(CalibrationUnavailable):
    """The same, and it will not for as long as the surface and the settings
    are these: the only failure the process caches keep (issue #846)."""


@dataclass(frozen=True)
class StochasticVol:
    ticker: str
    snapshot: date
    heston: Dict[str, float]
    #: The Heston fit, exact implied-vol errors (vol points).
    iv_rmse: float
    iv_worst: float
    n_quotes: int
    n_maturities: int
    feller: bool
    #: The leverage, K-major on its own grids: leverage_K_grid the PDE's
    #: spot nodes (not the Dupire grid's strikes), leverage_T_grid a column
    #: every PDE step (issue #227), finer than the surface's maturities.
    #: Pass both grids with it.
    leverage_flat: Tuple[float, ...]
    leverage_K_grid: Tuple[float, ...]
    leverage_T_grid: Tuple[float, ...]
    leverage_min: float
    leverage_max: float
    #: Share of leverage points held at the calibration's floor or cap: where
    #: E[v | S] could not be computed (no density there), the marginals are
    #: not the Dupire surface's.
    leverage_clamped_share: float
    #: The PDE's probability mass on those nodes at each step, averaged over
    #: the steps: how much of the distribution the surface is not matched on.
    leverage_clamped_mass: float
    #: How the leverage was calibrated: "fokker_planck_pde", and its time
    #: steps a year.
    leverage_method: str
    leverage_steps_per_year: int
    seconds: float


def _svi_w(sl: dict, k: float) -> float:
    x = k - sl["m"]
    return sl["a"] + sl["b"] * (sl["rho"] * x + math.sqrt(x * x + sl["sigma"] ** 2))


def forward_horizon(market: LocalVolMarket) -> Optional[float]:
    """The last expiry with a listed market forward, in years: the market
    curve's last pillar under chain_iv (the ticker's last accepted expiry in
    options.chain_iv_expiries), None under legacy, which has no forward
    curve to run out of. A curve continued on an index's forwards (#684)
    ends at the index's last expiry; its horizon stays the ticker's own last
    listed expiry, where the extension starts (see the module's note)."""
    extension = getattr(market, "extension", None)
    if extension is not None:
        return float(extension.anchor)
    curve = getattr(market, "curve", None)
    if curve is None or not curve.times:
        return None
    return float(curve.times[-1])


def _past_horizon(T: float, horizon: Optional[float]) -> bool:
    return horizon is not None and T > horizon + HORIZON_SLACK


def slices_past_horizon(market: LocalVolMarket) -> List[float]:
    """The maturities of the surface slices the Heston fit leaves out
    because they lie past forward_horizon (#671)."""
    horizon = forward_horizon(market)
    return [
        float(sl["ttm"])
        for sl in surface_slices(market.svi_slices)
        if float(sl["ttm"]) >= MIN_TTM and _past_horizon(float(sl["ttm"]), horizon)
    ]


def fit_horizon(market: LocalVolMarket) -> Optional[float]:
    """The Heston fit's horizon for the response: forward_horizon when the
    fit left slices out past it, None when it saw the whole surface."""
    return forward_horizon(market) if slices_past_horizon(market) else None


#: What horizon_warning says was fitted, when it is not Heston itself.
_FITTED = {"bates": "Bates", "merton": "Merton", "kou": "Kou"}


def horizon_warning(market: LocalVolMarket, model: str) -> Optional[Dict[str, str]]:
    """The response's warning when `model`'s fit left slices out
    (slices_past_horizon), None when it fitted every one: the fit's horizon
    is then the last expiry with a market forward, and a product past it
    reads the Heston dynamics extrapolated."""
    dropped = slices_past_horizon(market)
    horizon = forward_horizon(market)
    extension = getattr(market, "extension", None)
    if not dropped or horizon is None:
        return None
    expiry = market.valuation_date + timedelta(days=round(horizon * 365.0))
    listed = ", ".join(f"{t:.2f}y" for t in dropped)
    return {
        "code": "heston_fit_beyond_last_expiry",
        "severity": "warning",
        "message": (
            f"model='{model}': {_FITTED.get(model, 'Heston')} is fitted up to {horizon:.2f}y, the last "
            f"{market.ticker} option expiry with a market forward "
            f"({expiry.isoformat()}). The surface's slices past it ({listed}) are "
            + (
                "left out of the fit, which stays on the ticker's listed "
                f"options; past it the forwards follow {extension.proxy}'s."
                if extension is not None
                else "left out of the fit: their forward would be the last carry "
                "held flat, not one read from the market."
            )
        ),
    }


def heston_targets(
    market: LocalVolMarket,
    min_ttm: float = MIN_TTM,
) -> Tuple[List[float], List[float], List[float]]:
    """(strikes, ttms, implied vols) read off the SVI slices, k = ln(K/F_T)
    at the snapshot's spot, rate and dividend (the calibration's own
    convention, see LocalVolMarket.svi_slices). No slice past the last
    expiry with a market forward (forward_horizon, #671), none shorter than
    `min_ttm` (jump_models reads shorter ones than Heston)."""
    strikes: List[float] = []
    ttms: List[float] = []
    vols: List[float] = []
    horizon = forward_horizon(market)
    # The Dupire grid's slices only (#119): SLV's leverage is fitted on top
    # of this Heston, so both must see the same surface.
    for sl in surface_slices(market.svi_slices):
        T = float(sl["ttm"])
        if T < min_ttm or _past_horizon(T, horizon):
            continue
        w_atm = _svi_w(sl, 0.0)
        if not w_atm > 0.0:
            continue
        forward = market.spot * math.exp((market.rate - market.dividend) * T)
        sigma_atm = math.sqrt(w_atm / T)
        # Only where the slice was quoted: beyond, SVI extrapolates, and a
        # target there is the fit's own invention (#97: a -1.87 to +1.06 sd
        # quoted range at 2.2 years, a +1.5 sd target 25 vol points off).
        quoted = [q[0] for q in (sl.get("quotes") or [])]
        k_lo, k_hi = (min(quoted), max(quoted)) if quoted else (-math.inf, math.inf)
        for z in Z_POINTS:
            k = z * sigma_atm * math.sqrt(T)
            if not k_lo <= k <= k_hi:
                continue
            w = _svi_w(sl, k)
            if w > 0.0:
                strikes.append(forward * math.exp(k))
                ttms.append(T)
                vols.append(math.sqrt(w / T))
    return strikes, ttms, vols


def too_few_maturities(market: LocalVolMarket) -> str:
    """Why a surface with fewer than two target maturities cannot be fitted."""
    horizon = forward_horizon(market)
    within = (
        f" and within the last expiry with a market forward ({horizon:.2f}y)"
        if slices_past_horizon(market)
        else ""
    )
    return (
        f"the {market.ticker} surface of {market.valuation_date.isoformat()} "
        f"has fewer than two maturities beyond {MIN_TTM:g} years{within}: not "
        "enough term structure to fit Heston"
    )


def _refuse_poor_fit(
    ticker: str,
    snapshot: date,
    iv_rmse: float,
    iv_worst: float,
    n_quotes: int,
    n_maturities: int,
) -> None:
    if iv_rmse <= MAX_IV_RMSE:
        return
    raise CalibrationRefused(
        f"the Heston fit to the {ticker} surface of {snapshot.isoformat()} does "
        f"not reprice it: implied-vol RMSE of {iv_rmse * 100:.1f} vol points "
        f"(worst point {iv_worst * 100:.1f}) over {n_quotes} points on "
        f"{n_maturities} maturities, above the {MAX_IV_RMSE * 100:g} accepted"
    )


def refuse_clamped_leverage(sv: StochasticVol) -> None:
    """Raise when too much of the distribution sits where the leverage is held
    at its floor or cap (MAX_CLAMPED_MASS). The Heston fit under it stands, so
    `calibrate` does not call this: only what prices on the leverage does,
    through `calibrate_slv`."""
    if sv.leverage_clamped_mass <= MAX_CLAMPED_MASS:
        return
    raise CalibrationRefused(
        f"the stochastic-local-vol leverage of the {sv.ticker} surface of "
        f"{sv.snapshot.isoformat()} is held at its floor or cap on "
        f"{sv.leverage_clamped_mass:.2%} of the probability mass, above the "
        f"{MAX_CLAMPED_MASS:.2%} accepted: the model no longer gives the "
        f"surface's vanillas back (vol of vol fitted at "
        f"{sv.heston['xi']:.2f}). A lower vol of vol would need less leverage; "
        "local_vol reprices the surface without one"
    )


def keep_every_nth_spot(lev: dict, stride: int) -> dict:
    """The leverage (K-major) on every `stride`-th node of its spot grid, the
    last node always kept: the PDE's finer grid nests the coarser one, so the
    nodes kept are the coarser grid's and their values the finer solve's."""
    if stride <= 1:
        return lev
    K, nT, L = lev["K_grid"], len(lev["T_grid"]), lev["leverage_flat"]
    rows = list(range(0, len(K), stride))
    if rows[-1] != len(K) - 1:
        rows.append(len(K) - 1)
    return dict(
        lev,
        K_grid=[K[i] for i in rows],
        leverage_flat=[x for i in rows for x in L[i * nT : (i + 1) * nT]],
    )


def _calibrate(market: LocalVolMarket) -> StochasticVol:
    start = time.perf_counter()
    strikes, ttms, vols = heston_targets(market)
    if len({t for t in ttms}) < 2:
        raise CalibrationUnavailable(too_few_maturities(market))
    fit = cancellation.stoppable(
        qm.calibrate_heston,
        strikes,
        ttms,
        vols,
        market.spot,
        market.rate,
        market.dividend,
    )
    # Before the leverage: it is the expensive part, and it is not built on
    # a Heston that is refused.
    _refuse_poor_fit(
        market.ticker,
        market.valuation_date,
        float(fit["iv_rmse"]),
        float(fit["iv_worst"]),
        int(fit["n_quotes"]),
        int(fit["n_maturities"]),
    )
    heston = {k: float(fit[k]) for k in HESTON_KEYS}
    lev = qm.calibrate_slv_leverage_pde(
        market.spot,
        market.rate,
        market.dividend,
        heston,
        market.K_grid,
        market.T_grid,
        market.sigma_loc_flat,
        steps_per_year=SLV_PDE_STEPS_PER_YEAR,
        x_intervals=SLV_PDE_X_INTERVALS,
        x_concentration=SLV_PDE_X_CONCENTRATION,
        corrector_iterations=SLV_PDE_CORRECTOR_ITERATIONS,
        # The density moves on the curve SLVSimModel prices on (WP 32 F5).
        **market.curve_kwargs(),
    )
    lev = keep_every_nth_spot(lev, SLV_PDE_SPOT_STRIDE)
    L = lev["leverage_flat"]
    floor, cap = lev["leverage_floor"], lev["leverage_cap"]
    clamped = sum(1 for x in L if x <= floor * (1 + 1e-12) or x >= cap * (1 - 1e-12))
    return StochasticVol(
        ticker=market.ticker,
        snapshot=market.valuation_date,
        heston=heston,
        iv_rmse=float(fit["iv_rmse"]),
        iv_worst=float(fit["iv_worst"]),
        n_quotes=int(fit["n_quotes"]),
        n_maturities=int(fit["n_maturities"]),
        feller=bool(fit["feller"]),
        leverage_flat=tuple(L),
        leverage_K_grid=tuple(lev["K_grid"]),
        leverage_T_grid=tuple(lev["T_grid"]),
        leverage_min=min(L),
        leverage_max=max(L),
        leverage_clamped_share=clamped / len(L),
        leverage_clamped_mass=float(lev["clamped_mass"]),
        leverage_method="fokker_planck_pde",
        leverage_steps_per_year=SLV_PDE_STEPS_PER_YEAR,
        seconds=time.perf_counter() - start,
    )


_cache: KeyedCache[StochasticVol] = KeyedCache(_CACHE_SIZE)
_rates_guard = threading.Lock()
_log = logging.getLogger(LOGGER_NAME)


def store_key(market: LocalVolMarket) -> str:
    """Digest of everything the calibration reads: the Heston targets come
    from the SVI slices, the leverage from the Dupire grid."""
    return calibration_store.digest(
        {
            "method": METHOD,
            # 2: the leverage on its own time grid (issue #227); the fits
            # stored before it held a column over a surface interval.
            # 3: E[v|S] by kernel regression, smooth in the spot; the
            # nearest-strike average before it was noisy strike to strike.
            # 4: each column regularised in ln K, Tikhonov with alpha by
            # the discrepancy principle (#431).
            # 5: the forward Fokker-Planck PDE (#454).
            "leverage": 5,
            "pde_steps_per_year": SLV_PDE_STEPS_PER_YEAR,
            "pde_x_intervals": SLV_PDE_X_INTERVALS,
            "pde_spot_stride": SLV_PDE_SPOT_STRIDE,
            "ticker": market.ticker,
            "snapshot": market.valuation_date.isoformat(),
            "spot": market.spot,
            # On the market's curve the leverage reads the curve alone, not
            # the flat (rate, dividend) at the product's horizon. Heston
            # reads the slices and that flat (r, q) (heston_targets,
            # qm.calibrate_heston), but only through the forward its
            # targets' strikes sit at, F e^k, and the discount: its
            # residuals, (model - market) / vega, are homogeneous of degree
            # one in (F, K) and in the discount, so its implied vols are a
            # function of the forward moneyness K / F alone (the SVI
            # slices' own coordinate, Bossu 2014, §2-4.1) and the fit does
            # not depend on (r, q) but for the optimiser's rounding: 4e-7
            # on kappa, 5e-8 on xi, below 2e-9 on v0, theta and rho between
            # the flat rate of the old interpolated zero curve and the
            # curve's own, AAPL and SPY 2026-12-16 at 1 to 5 years (#719).
            # The key leaves them out on purpose: one calibration serves
            # every horizon (WP 32 F5); test_stochastic_vol checks the
            # invariance.
            **(
                {"curve": market.curve.key()}
                if market.curve is not None
                else {"rate": market.rate, "dividend": market.dividend}
            ),
            "slices": market.svi_slices,
            "K": market.K_grid,
            "T": market.T_grid,
            "sigma": market.sigma_loc_flat,
        }
    )


_TUPLE_FIELDS = ("leverage_flat", "leverage_K_grid", "leverage_T_grid")


def _load(key: str) -> Optional[StochasticVol]:
    return calibration_store.load(f"{PREFIX}/{key}", StochasticVol, _TUPLE_FIELDS)


def _save(key: str, sv: StochasticVol) -> None:
    calibration_store.save(f"{PREFIX}/{key}", sv, _TUPLE_FIELDS, "stochastic-vol")


def remembered_rates(ticker: str) -> List[float]:
    """The rates this ticker was last calibrated at, most recent first."""
    try:
        raw = get_storage().read_json(f"{RATES_PREFIX}/{ticker}") or {}
    except Exception:  # noqa: BLE001
        return []
    return [float(r) for r in raw.get("rates", [])]


def _remember_rate(ticker: str, rate: float) -> None:
    with _rates_guard:
        rates = remembered_rates(ticker)
        if rates[:1] == [rate]:
            return
        rates = ([rate] + [r for r in rates if r != rate])[:REMEMBERED_RATES]
        try:
            get_storage().write_json(f"{RATES_PREFIX}/{ticker}", {"rates": rates})
        except Exception:  # noqa: BLE001
            _log.exception("could not remember the calibration rate")


def calibrate(market: LocalVolMarket) -> StochasticVol:
    """Heston and SLV leverage for this market surface: from the process
    cache, else the store, else calibrated (and stored). Two concurrent
    requests for the same surface calibrate it once."""
    key = store_key(market)

    def compute() -> StochasticVol:
        stored = _load(key)
        if stored is not None:
            # A fit stored before the rule existed is refused like a new one.
            _refuse_poor_fit(
                stored.ticker,
                stored.snapshot,
                stored.iv_rmse,
                stored.iv_worst,
                stored.n_quotes,
                stored.n_maturities,
            )
            return stored
        with tracer.start_as_current_span(
            "calibration.stochastic_vol",
            attributes={"qm.valuation_date": str(market.valuation_date)},
        ):
            try:
                result = _calibrate(market)
            except (RuntimeError, ValueError) as exc:
                if isinstance(exc, CalibrationUnavailable):
                    raise
                if isinstance(exc, qm.InvalidInput):
                    raise CalibrationRefused(str(exc)) from exc
                raise CalibrationUnavailable(str(exc)) from exc
        _save(key, result)
        return result

    with cancellation.calibrating(
        f"Heston and its local-vol leverage to the {market.ticker} surface"
    ):
        result = _cache.get(key, compute, refusals=(CalibrationRefused,))
    _remember_rate(market.ticker, round(market.rate, 10))
    return result


def calibrate_slv(market: LocalVolMarket) -> StochasticVol:
    """`calibrate`, for a price or paths under SLV: refused when the leverage
    does not reprice the surface (refuse_clamped_leverage)."""
    result = calibrate(market)
    refuse_clamped_leverage(result)
    return result


__all__ = [
    "CalibrationRefused",
    "CalibrationUnavailable",
    "HESTON_KEYS",
    "MAX_CLAMPED_MASS",
    "MAX_IV_RMSE",
    "MIN_TTM",
    "SLV_PDE_STEPS_PER_YEAR",
    "SLV_STEPS_PER_YEAR",
    "StochasticVol",
    "Z_POINTS",
    "calibrate",
    "calibrate_slv",
    "fit_horizon",
    "forward_horizon",
    "heston_targets",
    "horizon_warning",
    "refuse_clamped_leverage",
    "slices_past_horizon",
    "remembered_rates",
    "store_key",
]
