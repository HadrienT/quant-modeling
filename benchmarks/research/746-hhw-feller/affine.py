"""The affine stand-ins of Heston-Hull-White, re-implemented independently of
the C++ (RK4 on a fine tau mesh rather than the C++'s frozen-coefficient
Riccati steps): H1-HW (sqrt(v) -> E sqrt(v), Grzelak & Oosterlee 2011 §3)
and #714's linear stand-in (sqrt(v) -> a(t) + b(t) v), with the regression
moments either under the risk-neutral law (#714, what the C++ ships) or
supplied by the caller (candidate "T-forward regression").

Riccati system (heston_hull_white_h1.hpp, H1LinearHWCharacteristicFunction):
with s = sigma_r B(tau), a, b at t = T - tau,
  dC/dtau = 1/2 iu (iu - 1) (1 + 2 rho_sr s b)
            - (kappa + rho_vr xi s b - iu xi (rho_sv + rho_vr s b)) C + 1/2 xi^2 C^2
  dA/dtau = 1/2 iu (iu - 1) (s^2 + 2 rho_sr s a) + (kappa theta + (iu - 1) rho_vr xi s a) C
"""

from __future__ import annotations

import math

import numpy as np

from hhw_common import Case, sqrt_regression


def regression_tables(c: Case, n=400, cap=True, ab_fn=None):
    """a(t), b(t) on t-nodes 0..T (n+1); ab_fn(t) overrides the risk-neutral regression."""
    t = np.linspace(0.0, c.T, n + 1)
    ab = np.array([ab_fn(ti) if ab_fn else sqrt_regression(c, ti) for ti in t])
    a, b = ab[:, 0].copy(), ab[:, 1].copy()
    if cap and c.rho_sr < 0:
        s = c.s(t)
        ev = c.theta + (c.v0 - c.theta) * np.exp(-c.kappa * t)
        bmax = np.where(
            s > 0, 1.0 / (2 * abs(c.rho_sr) * np.maximum(s, 1e-300)), np.inf
        )
        capped = b > bmax
        mean = a + b * ev
        b = np.where(capped, bmax, b)
        a = np.where(capped, mean - b * ev, a)
    return t, a, b


def affine_phi(u, c: Case, mode="linear", steps=2000, ab_fn=None, tables=None):
    """phi(u) = E^T[e^{iu ln(F_T/F_0)}] under the affine stand-in.
    mode: 'h1' (b = 0, a = E sqrt v), 'linear' (#714), 'none' (a = b = 0: plain Heston + bond).
    """
    u = np.asarray(u, dtype=float)
    iu = 1j * u
    q = 0.5 * iu * (iu - 1.0)
    if tables is None:
        tables = regression_tables(c, ab_fn=ab_fn)
    tt, at, bt = tables
    if mode == "h1":
        from hhw_common import cir_power_moment

        at = np.array(
            [cir_power_moment(c.v0, c.kappa, c.theta, c.xi, ti, 0.5) for ti in tt]
        )
        bt = np.zeros_like(at)
    elif mode == "none":
        at = np.zeros_like(at)
        bt = np.zeros_like(at)

    def coeffs(tau):
        t = c.T - tau
        a = np.interp(t, tt, at)
        b = np.interp(t, tt, bt)
        s = c.s_tau(tau)
        return a, b, s

    def rhs(tau, C):
        a, b, s = coeffs(tau)
        dC = (
            q * (1 + 2 * c.rho_sr * s * b)
            - (
                c.kappa
                + c.rho_vr * c.xi * s * b
                - iu * c.xi * (c.rho_sv + c.rho_vr * s * b)
            )
            * C
            + 0.5 * c.xi**2 * C * C
        )
        dA = (
            q * (s * s + 2 * c.rho_sr * s * a)
            + (c.kappa * c.theta + (iu - 1) * c.rho_vr * c.xi * s * a) * C
        )
        return dC, dA

    h = c.T / steps
    C = np.zeros_like(iu)
    A = np.zeros_like(iu)
    tau = 0.0
    for _ in range(steps):
        k1c, k1a = rhs(tau, C)
        k2c, k2a = rhs(tau + h / 2, C + h / 2 * k1c)
        k3c, k3a = rhs(tau + h / 2, C + h / 2 * k2c)
        k4c, k4a = rhs(tau + h, C + h * k3c)
        C = C + h / 6 * (k1c + 2 * k2c + 2 * k3c + k4c)
        A = A + h / 6 * (k1a + 2 * k2a + 2 * k3a + k4a)
        tau += h
    return np.exp(A + C * c.v0)
