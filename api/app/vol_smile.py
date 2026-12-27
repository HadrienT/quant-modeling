"""The implied-volatility smile of an underlying on a date, from the stored
option chains — what a desk marks its equity derivatives against.

One calibration per (ticker, option-chain snapshot): market_snapshot.py
cleans the stored quotes and fits one SVI slice per maturity (Gatheral's raw
SVI, total variance w(k) = a + b(ρ(k − m) + √((k − m)² + σ²)) at log-
moneyness k = ln(K / F_T)), then builds the Dupire local-vol grid from them.
Both are kept, on the same slices (market_snapshot.surface_slices, #119):

- `implied_vol(K, T)` reads the SVI surface the way the C++ SVISurface does
  (market/svi_surface.hpp): total variance linear in T at fixed k between the
  two bracketing slices. Beyond the calibrated maturities the implied vol is
  held flat in T at the nearest slice's (the C++ class holds total variance
  flat instead, which blows the vol up as T → 0 — not a mark anyone would
  quote). Sticky strike: k is measured at the snapshot's forward, so a
  strike keeps its vol when spot moves between snapshots.
- `K_grid / T_grid / sigma_loc_flat` feed the local-vol Monte-Carlo (the
  scripting engine's `local_vol` model).

A smile exists only where data-ingest stores option chains (a fixed US
universe) and only for dates within market_snapshot.MAX_SNAPSHOT_GAP_DAYS of
a snapshot; everywhere else there is none, and the caller says so.
"""

from __future__ import annotations

import bisect
import math
from dataclasses import dataclass
from datetime import date
from functools import lru_cache
from typing import TYPE_CHECKING, Callable, Dict, List, Optional

from . import db, market_snapshot

if TYPE_CHECKING:
    from . import chain_iv


@dataclass(frozen=True)
class Smile:
    ticker: str
    snapshot: date
    spot: float  # the close the calibration used
    rate: float
    dividend: float
    slices: tuple  # of dicts: ttm, a, b, rho, m, sigma, rmse, converged, ...
    K_grid: tuple
    T_grid: tuple
    sigma_loc_flat: tuple
    #: chain_iv only: the market's accepted expiries and forward curve, as
    #: market_snapshot.local_vol_market built them (WP 32 F5). The SLV
    #: leverage is calibrated on that curve and the scripts priced on it,
    #: as on the Pricing page (#679); empty / None under legacy.
    expiries: tuple = ()
    curve: Optional["chain_iv.MarketCurve"] = None

    @property
    def ttms(self) -> List[float]:
        return [s["ttm"] for s in self.slices]

    def forward(self, T: float) -> float:
        """The snapshot's forward at T, where the slices measure k = ln K / F:
        the market's forward curve when there is one (chain_iv, the forwards
        calibrate_vol_surface fitted the slices at, #687), else the flat
        carry S e^{(r - q) T}."""
        if self.curve is not None:
            return self.curve.forward(self.spot, T)
        return self.spot * math.exp((self.rate - self.dividend) * T)

    @staticmethod
    def _w(sl: dict, k: float) -> float:
        x = k - sl["m"]
        return sl["a"] + sl["b"] * (sl["rho"] * x + math.sqrt(x * x + sl["sigma"] ** 2))

    def implied_vol(self, K: float, T: float) -> float:
        """Black-Scholes implied vol at strike K and maturity T (years)."""
        ttms = self.ttms
        Tc = min(max(T, ttms[0]), ttms[-1])
        k = math.log(K / self.forward(Tc))
        if len(ttms) == 1:
            w = self._w(self.slices[0], k)
        else:
            i = min(max(bisect.bisect_right(ttms, Tc) - 1, 0), len(ttms) - 2)
            T0, T1 = ttms[i], ttms[i + 1]
            lam = (Tc - T0) / (T1 - T0)
            w = (1 - lam) * self._w(self.slices[i], k) + lam * self._w(
                self.slices[i + 1], k
            )
        return math.sqrt(max(w, 0.0) / Tc)

    def dvol_dK(self, K: float, T: float) -> float:
        """Skew ∂σ/∂K at fixed T, by a central difference of 0.1 % of K."""
        h = 1e-3 * K
        return (self.implied_vol(K + h, T) - self.implied_vol(K - h, T)) / (2 * h)

    def market(self) -> "market_snapshot.LocalVolMarket":
        """The surface as market_snapshot built it: what
        stochastic_vol.calibrate fits Heston and the SLV leverage to."""
        return market_snapshot.LocalVolMarket(
            ticker=self.ticker,
            valuation_date=self.snapshot,
            spot=self.spot,
            dividend=self.dividend,
            K_grid=list(self.K_grid),
            T_grid=list(self.T_grid),
            sigma_loc_flat=list(self.sigma_loc_flat),
            svi_slices=[dict(s) for s in self.slices],
            rate=self.rate,
            expiries=self.expiries,
            curve=self.curve,
        )

    def curve_kwargs(self, spot: float) -> Dict[str, List[float]]:
        """price_script's forward_times / forwards / forward_dfs for a
        script priced from `spot`: the market's curve with every forward
        moved in proportion to the spot (F(t) / S held, the carry of the
        snapshot), so that a mark on a later close, or a bumped spot, moves
        its forwards with it. price_script reads ln F(t) / S against the
        spot it is given: the snapshot's forwards passed unscaled would pin
        the forward and give a zero delta. Empty under legacy."""
        if self.curve is None:
            return {}
        kw = self.curve.kwargs()
        scale = spot / self.spot
        kw["forwards"] = [f * scale for f in kw["forwards"]]
        return kw

    def fit_quality(self) -> Dict[str, float]:
        rmses = [s.get("rmse", float("nan")) for s in self.slices]
        return {
            "slices": float(len(self.slices)),
            "max_rmse": max(rmses) if rmses else float("nan"),
            "converged": float(sum(1 for s in self.slices if s.get("converged"))),
        }


@lru_cache(maxsize=64)
def _calibrated(ticker: str, snapshot: date, rate: float) -> Optional[Smile]:
    try:
        m = market_snapshot.local_vol_market(ticker, rate, snapshot)
    except market_snapshot.MarketDataUnavailable:
        return None
    slices = m.surface_slices()
    if not slices:
        return None
    return Smile(
        ticker=ticker,
        snapshot=m.valuation_date,
        spot=m.spot,
        rate=rate,
        dividend=m.dividend,
        slices=tuple(slices),
        K_grid=tuple(m.K_grid),
        T_grid=tuple(m.T_grid),
        sigma_loc_flat=tuple(m.sigma_loc_flat),
        expiries=tuple(m.expiries),
        curve=m.curve,
    )


def snapshot_for(ticker: Optional[str], d: date) -> Optional[date]:
    """The option-chain snapshot valid on `d`: the latest stored on or
    before it, at most MAX_SNAPSHOT_GAP_DAYS old; None where there is none.
    Under chain_iv it is the date the surface is read on, a trading session
    (market_snapshot.snapshot_date, issue #936)."""
    if not ticker:
        return None
    try:
        if market_snapshot.option_data() == "chain_iv":
            snap = market_snapshot.snapshot_date(ticker, d)
        else:
            snap = db.options_snapshot_date_on_or_before(ticker.upper(), d)
    except (db.StoreUnavailable, market_snapshot.MarketDataUnavailable):
        return None
    if snap is None or (d - snap).days > market_snapshot.MAX_SNAPSHOT_GAP_DAYS:
        return None
    return snap


def smile_for(
    ticker: Optional[str], d: date, rate_at: Callable[[date], float]
) -> Optional[Smile]:
    """The smile valid on `d`. One calibration per (ticker, snapshot): its
    forwards use `rate_at(snapshot)` — the one-year zero rate of the
    currency's curve on the snapshot date — whatever the option being
    marked, so the surface does not depend on who asks for it."""
    snap = snapshot_for(ticker, d)
    if snap is None:
        return None
    return _calibrated(ticker.upper(), snap, round(rate_at(snap), 6))


__all__ = ["Smile", "smile_for", "snapshot_for"]
