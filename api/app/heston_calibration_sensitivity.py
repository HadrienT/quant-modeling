"""How Heston's calibrated parameters move with the implied vols they were
fitted to (issue #653): dp/dq by the implicit function theorem on
calibrate_heston's least-squares objective, the structure of
hull_white_calibration_sensitivity (market/hull_white_calibration.cpp, #320,
#637).

calibrate_heston (market/heston_calibration.hpp) minimises
C(p; q) = 1/2 sum_j r_j(p, q)^2 with

    r_j = (C_heston(p, K_j, T_j) - C_black(q_j)) / vega_black(q_j),

each quote priced as its out-of-the-money option (put-call parity cancels in
the difference, so calls are used here), at the forward spot e^{(r-d)T} and
the discount e^{-rT}. At the optimum the gradient G(p; q) = J^T r vanishes,
J = dr/dp, so

    dp/dq_j = -(dG/dp)^{-1} dG/dq_j.

r_j is rebuilt exactly from heston_iv_errors (the objective's own implied-vol
errors e_j, so C_heston = C_black(q_j + e_j)): no new binding. With
vega' = d vega / d sigma (the vomma),

    dr_j/dq_j = -1 - r_j vega'_j / vega_j,   dJ_j/dq_j = -J_j vega'_j / vega_j,
    dG/dq_j = -J_j (1 + 2 r_j vega'_j / vega_j).

dG/dp is the full Hessian: the central difference of G at the Jacobian's own
steps (#637: a step ten times the Jacobian's biased the xVA map by ~0.1 %).
Gauss-Newton's J^T J drops the residuals' curvature sum_j r_j d2r_j/dp2;
`gauss_newton=True` keeps only it, to measure what that term is worth.

A parameter calibrate_heston left on one of its bounds stays there when a
quote moves (to first order): it is frozen, its row 0, and the system is
solved for the others.
"""

from __future__ import annotations

import math
import threading
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from typing import Dict, List, Sequence, Tuple

import numpy as np
import quantmodeling as qm

HESTON_KEYS = ("v0", "kappa", "theta", "xi", "rho")
#: calibrate_heston's bounds (HestonSurfaceObjective::lower_bounds /
#: upper_bounds, deterministic rates).
LOWER = (1e-4, 0.05, 1e-4, 0.05, -0.99)
UPPER = (2.0, 15.0, 2.0, 4.0, 0.99)
#: The Jacobian's step: relative for v0, kappa, theta and xi, absolute for
#: rho. Measured on a synthetic Heston surface and on SPY (#653): dp/dq moves
#: by less than 1e-4 relative between steps of 1e-3 and 1e-4, against a
#: recalibration; 1e-2 shifts it by ~1e-3.
STEP = 1e-3
#: Threads the Hessian's columns are computed on (heston_iv_errors releases
#: the GIL): 10 gradients of 11 surface pricings each.
WORKERS = 8
#: calibrate_heston's vega floor, relative to the forward.
_VEGA_FLOOR = 1e-8


@dataclass(frozen=True)
class CalibrationSensitivity:
    """dp/dq: `dp_dq[i][j]` = d p_i / d q_j, p in HESTON_KEYS order, q the
    implied vols in input order, per 1.00 of vol."""

    dp_dq: np.ndarray
    #: The parameters held on a calibration bound (their rows are zero).
    frozen: Tuple[str, ...]
    #: The objective's residuals at the fit (vega-scaled, ~vol points).
    residuals: np.ndarray
    #: |G| at the fit: how far the fit's own optimality condition is from 0.
    gradient_norm: float
    #: Condition number of the free parameters' Hessian.
    condition: float
    #: Surface evaluations (COS prices of every quote) the map cost.
    evaluations: int


def _n(x: float) -> float:
    return 0.5 * math.erfc(-x / math.sqrt(2.0))


def _black(forward, strike, ttm, vol, discount):
    """Black-76 call, vega and vomma (d vega / d vol)."""
    s = vol * math.sqrt(ttm)
    d1 = (math.log(forward / strike) + 0.5 * s * s) / s
    d2 = d1 - s
    call = discount * (forward * _n(d1) - strike * _n(d2))
    vega = discount * forward * math.exp(-0.5 * d1 * d1) / math.sqrt(2 * math.pi)
    vega *= math.sqrt(ttm)
    return call, vega, vega * d1 * d2 / vol


class _Objective:
    """calibrate_heston's residuals, rebuilt from heston_iv_errors."""

    def __init__(self, strikes, ttms, vols, spot, rate, dividend):
        self.strikes, self.ttms = list(strikes), list(ttms)
        self.vols = [float(v) for v in vols]
        self.spot, self.rate, self.dividend = spot, rate, dividend
        self.fwd = [spot * math.exp((rate - dividend) * t) for t in ttms]
        self.df = [math.exp(-rate * t) for t in ttms]
        self.market = []
        for K, T, v, F, D in zip(self.strikes, ttms, self.vols, self.fwd, self.df):
            c, vega, vomma = _black(F, K, T, v, D)
            if vega < _VEGA_FLOOR * F:
                raise ValueError(
                    f"the quote K={K:g}, T={T:g} has no vega: it says nothing "
                    "about volatility and cannot carry a vega"
                )
            self.market.append((c, vega, vomma))
        self.evaluations = 0
        self._lock = threading.Lock()

    def residuals(self, p: Sequence[float]) -> np.ndarray:
        with self._lock:
            self.evaluations += 1
        errors = qm.heston_iv_errors(
            self.strikes,
            self.ttms,
            self.vols,
            self.spot,
            self.rate,
            self.dividend,
            dict(zip(HESTON_KEYS, (float(x) for x in p))),
        )["iv_errors"]
        r = np.empty(len(errors))
        for j, e in enumerate(errors):
            if not math.isfinite(e):
                raise ValueError(
                    f"Heston prices the quote K={self.strikes[j]:g}, "
                    f"T={self.ttms[j]:g} outside Black's range, or not at all: "
                    "no implied vol"
                )
            K, T, v, F, D = (
                self.strikes[j],
                self.ttms[j],
                self.vols[j],
                self.fwd[j],
                self.df[j],
            )
            c_model = _black(F, K, T, v + e, D)[0]
            r[j] = (c_model - self.market[j][0]) / self.market[j][1]
        return r


def _steps(p: Sequence[float], step: float) -> List[float]:
    return [step * abs(x) if i < 4 else step for i, x in enumerate(p)]


def calibration_sensitivity(
    strikes: Sequence[float],
    ttms: Sequence[float],
    vols: Sequence[float],
    spot: float,
    rate: float,
    dividend: float,
    heston: Dict[str, float],
    step: float = STEP,
    gauss_newton: bool = False,
) -> CalibrationSensitivity:
    """dp/dq at the calibrated `heston` of the targets (strikes, ttms, vols)
    calibrate_heston was given, with the same spot, rate and dividend."""
    obj = _Objective(strikes, ttms, vols, spot, rate, dividend)
    p0 = np.array([float(heston[k]) for k in HESTON_KEYS])
    frozen = [
        i
        for i in range(5)
        if p0[i] <= LOWER[i] + 1e-6 * max(abs(LOWER[i]), 1e-3)
        or p0[i] >= UPPER[i] - 1e-6 * max(abs(UPPER[i]), 1e-3)
    ]
    free = [i for i in range(5) if i not in frozen]
    if not free:
        raise ValueError("every Heston parameter sits on a calibration bound")
    h = _steps(p0, step)

    def bumped(p, i, s):
        x = p.copy()
        x[i] += s
        return x

    def jacobian(p):
        # J[:, a] = dr/dp_free[a], central differences
        return np.column_stack(
            [
                (obj.residuals(bumped(p, i, h[i])) - obj.residuals(bumped(p, i, -h[i])))
                / (2 * h[i])
                for i in free
            ]
        )

    def gradient(p):
        return jacobian(p).T @ obj.residuals(p)

    J = jacobian(p0)
    r = obj.residuals(p0)
    if gauss_newton:
        H = J.T @ J
    else:
        with ThreadPoolExecutor(max_workers=WORKERS) as pool:
            up = pool.map(lambda i: gradient(bumped(p0, i, h[i])), free)
            down = pool.map(lambda i: gradient(bumped(p0, i, -h[i])), free)
            H = np.column_stack(
                [(u - d) / (2 * h[i]) for u, d, i in zip(up, down, free)]
            )
        H = 0.5 * (H + H.T)
    # dG/dq_j = -J_j (1 + 2 r_j vomma_j / vega_j)
    scale = np.array([1.0 + 2.0 * r[j] * m[2] / m[1] for j, m in enumerate(obj.market)])
    dG_dq = -(J * scale[:, None]).T  # (free, n)
    try:
        sol = -np.linalg.solve(H, dG_dq)
    except np.linalg.LinAlgError as exc:
        raise ValueError(
            "the implied vols do not determine Heston's free parameters "
            "separately (singular Hessian)"
        ) from exc
    dp_dq = np.zeros((5, len(obj.vols)))
    dp_dq[free, :] = sol
    return CalibrationSensitivity(
        dp_dq=dp_dq,
        frozen=tuple(HESTON_KEYS[i] for i in frozen),
        residuals=r,
        gradient_norm=float(np.linalg.norm(J.T @ r)),
        condition=float(np.linalg.cond(H)),
        evaluations=obj.evaluations,
    )


__all__ = [
    "CalibrationSensitivity",
    "HESTON_KEYS",
    "STEP",
    "calibration_sensitivity",
]
