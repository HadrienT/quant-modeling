"""Candidate E: the exact characteristic function of Heston-Hull-White by a
partial Fourier transform in ln F and finite differences in v.

Under the T-forward measure (ln F, v) is a two-dimensional Markov diffusion
whose coefficients depend on (t, v) only (hhw_common's docstring; Grzelak &
Oosterlee 2012 §2.2 Lemma 2.2). So phi(u) = E^T[e^{iu ln(F_T/F_0)}] =
g(T, v0), with g the solution, in tau = T - t, of the one-dimensional
complex parabolic PDE (the backward Kolmogorov equation of e^{iux} g(tau, v),
as Leung & Lorig 2026, kbase arxiv-2602.00858 §7: "a Fourier transform in
the log-price variable removes that variable and leaves a one-dimensional
parabolic equation ... with a complex first-order coefficient"):

  g_tau = 1/2 xi^2 v g_vv
        + [kappa theta - kappa v - rho_vr xi s sqrt(v) + iu xi (rho_sv v + rho_vr s sqrt(v))] g_v
        + 1/2 iu (iu - 1) (v + 2 rho_sr s sqrt(v) + s^2) g,          g(0, v) = 1.

No approximation of sqrt(v) anywhere. To keep the grid coarse, g is written
as the affine control times a correction, g = exp(A_c + C_c v) h, where
(A_c, C_c) solve the Riccati system of an affine stand-in sqrt(v) ~ a + b v
(a = b = 0: Heston's own C; a, b = #714's regression: the linear stand-in).
Since the stand-in's Riccati equations cancel everything affine, h solves

  h_tau = 1/2 xi^2 v h_vv + [D(v) + xi^2 v C_c] h_v
        + s e(v) [rho_vr xi (iu - 1) C_c + iu (iu - 1) rho_sr] h,   h(0, v) = 1,

with e(v) = sqrt(v) - a - b v the stand-in's residual: h = 1 wherever the
stand-in is exact. This is exact for any (a, b); the choice only moves the
discretisation error.

At v = 0 the diffusion and every sqrt(v) term vanish and the drift is
kappa theta > 0: the PDE itself is the boundary condition, discretised
one-sided into the domain (Fichera; Andersen, Itkin & Kazbek 2026, kbase
arxiv-2606.27335 §2.2, eq. 18, "the PDE itself with the substitution v = 0
serves as an appropriate boundary condition"; Haentjens & in 't Hout 2011,
arxiv-1111.4087, do the same on the full 3D HHW PDE). At v_max the drift
points inward and h_vv is dropped. Grid in v: in 't Hout & Foulon's sinh
grid clustered at 0 (arxiv-0811.3427). Time: Crank-Nicolson on a mesh
graded towards tau = 0, where C_c turns.
"""

from __future__ import annotations

import math

import numpy as np

from hhw_common import Case, sqrt_regression
from affine import regression_tables


def sinh_grid(M, vmax, dscale):
    c = np.linspace(0.0, math.asinh(vmax / dscale), M + 1)
    return dscale * np.sinh(c)


def fd_matrices(v):
    """Nonuniform 3-point first and second derivative weights (rows j: [j-1, j, j+1]),
    plus one-sided second-order first derivative at both ends."""
    M = len(v) - 1
    hm = np.diff(v)[:-1]
    hp = np.diff(v)[1:]
    d1 = np.zeros((M + 1, 3))
    d2 = np.zeros((M + 1, 3))
    d1[1:M, 0] = -hp / (hm * (hm + hp))
    d1[1:M, 1] = (hp - hm) / (hm * hp)
    d1[1:M, 2] = hm / (hp * (hm + hp))
    d2[1:M, 0] = 2 / (hm * (hm + hp))
    d2[1:M, 1] = -2 / (hm * hp)
    d2[1:M, 2] = 2 / (hp * (hm + hp))
    # forward at 0 on (0, 1, 2), backward at M on (M-2, M-1, M)
    h1, h2 = v[1] - v[0], v[2] - v[1]
    f0 = np.array(
        [
            -(2 * h1 + h2) / (h1 * (h1 + h2)),
            (h1 + h2) / (h1 * h2),
            -h1 / (h2 * (h1 + h2)),
        ]
    )
    g1, g2 = v[M - 1] - v[M - 2], v[M] - v[M - 1]
    fM = np.array(
        [
            g2 / (g1 * (g1 + g2)),
            -(g1 + g2) / (g1 * g2),
            (g1 + 2 * g2) / (g2 * (g1 + g2)),
        ]
    )
    return d1, d2, f0, fM


def control_riccati(u, c: Case, tables, tau_nodes, substeps=8):
    """C_c, A_c of the affine stand-in (a, b from tables) at tau_nodes (RK4)."""
    iu = 1j * np.asarray(u, dtype=float)
    q = 0.5 * iu * (iu - 1.0)
    tt, at, bt = tables

    def rhs(tau, C):
        t = c.T - tau
        a = np.interp(t, tt, at)
        b = np.interp(t, tt, bt)
        s = c.s_tau(tau)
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

    Cs = [np.zeros_like(iu)]
    As = [np.zeros_like(iu)]
    C = Cs[0].copy()
    A = As[0].copy()
    for k in range(len(tau_nodes) - 1):
        t0, t1 = tau_nodes[k], tau_nodes[k + 1]
        h = (t1 - t0) / substeps
        tau = t0
        for _ in range(substeps):
            k1c, k1a = rhs(tau, C)
            k2c, k2a = rhs(tau + h / 2, C + h / 2 * k1c)
            k3c, k3a = rhs(tau + h / 2, C + h / 2 * k2c)
            k4c, k4a = rhs(tau + h, C + h * k3c)
            C = C + h / 6 * (k1c + 2 * k2c + 2 * k3c + k4c)
            A = A + h / 6 * (k1a + 2 * k2a + 2 * k3a + k4a)
            tau += h
        Cs.append(C.copy())
        As.append(A.copy())
    return np.array(Cs), np.array(As)


def _thomas_batched(lo, di, up, rhs):
    """Solve tridiagonal systems along axis 1, batched along axis 0 (complex)."""
    n = di.shape[1]
    cp = np.empty_like(di)
    dp = np.empty_like(rhs)
    cp[:, 0] = up[:, 0] / di[:, 0]
    dp[:, 0] = rhs[:, 0] / di[:, 0]
    for j in range(1, n):
        m = di[:, j] - lo[:, j] * cp[:, j - 1]
        cp[:, j] = up[:, j] / m if j < n - 1 else 0.0
        dp[:, j] = (rhs[:, j] - lo[:, j] * dp[:, j - 1]) / m
    x = np.empty_like(rhs)
    x[:, -1] = dp[:, -1]
    for j in range(n - 2, -1, -1):
        x[:, j] = dp[:, j] - cp[:, j] * x[:, j + 1]
    return x


def power_grid(M, vmax, p):
    return vmax * (np.arange(M + 1) / M) ** p


def fourier_fd_phi(
    u,
    c: Case,
    M=60,
    Nt=40,
    vmax=None,
    dscale=None,
    control="linear",
    tables=None,
    grade=2.0,
    return_h=False,
    power=None,
):
    """phi(u) by the partial-Fourier finite-difference route (vectorised over u)."""
    u = np.atleast_1d(np.asarray(u, dtype=float))
    iu = 1j * u
    Nu = len(u)
    if vmax is None:
        # far tail of the stationary gamma law and of the start: generous
        vmax = max(8 * c.theta + 8 * c.xi**2 / (2 * c.kappa), 10 * c.v0, 2.0)
    if dscale is None:
        dscale = c.v0 / 5
    v = sinh_grid(M, vmax, dscale) if power is None else power_grid(M, vmax, power)
    sv = np.sqrt(v)
    d1, d2, f0, fM = fd_matrices(v)
    if tables is None:
        tables = regression_tables(c)
    if control in ("heston", "none"):
        tt = tables[0]
        tables = (tt, np.zeros_like(tt), np.zeros_like(tt))
    tt, at, bt = tables
    tau = c.T * (np.arange(Nt + 1) / Nt) ** grade
    taum = 0.5 * (tau[1:] + tau[:-1])
    # control at nodes and midpoints, interleaved
    all_tau = np.empty(2 * Nt + 1)
    all_tau[0::2] = tau
    all_tau[1::2] = taum
    Cc, Ac = control_riccati(u, c, tables, all_tau, substeps=4)
    if control == "none":  # solve for g itself (a test of the discretisation)
        Cc, Ac = np.zeros_like(Cc), np.zeros_like(Ac)

    def operator(tau_, Cc_):
        """Rows of L (lo, di, up) and the two extra one-sided entries, shape (Nu, M+1)."""
        t = c.T - tau_
        a = np.interp(t, tt, at)
        b = np.interp(t, tt, bt)
        s = c.s_tau(tau_)
        e = sv - a - b * v
        D = (c.kappa * c.theta - c.kappa * v - c.rho_vr * c.xi * s * sv)[None, :] + iu[
            :, None
        ] * c.xi * (c.rho_sv * v + c.rho_vr * s * sv)[None, :]
        drift = D + c.xi**2 * v[None, :] * Cc_[:, None]
        if control == "none":
            pot = (0.5 * iu * (iu - 1))[:, None] * (v + 2 * c.rho_sr * s * sv + s * s)[
                None, :
            ]
        else:
            pot = (
                s
                * e[None, :]
                * (
                    c.rho_vr * c.xi * (iu - 1)[:, None] * Cc_[:, None]
                    + (iu * (iu - 1) * c.rho_sr)[:, None]
                )
            )
        diff = 0.5 * c.xi**2 * v
        lo = drift * d1[None, :, 0] + diff[None, :] * d2[None, :, 0]
        di = drift * d1[None, :, 1] + diff[None, :] * d2[None, :, 1] + pot
        up = drift * d1[None, :, 2] + diff[None, :] * d2[None, :, 2]
        # boundary rows: drift * one-sided d1 (+ potential), no diffusion
        r0 = drift[:, 0:1] * f0[None, :]  # entries at (0, 1, 2)
        rM = drift[:, -1:] * fM[None, :]  # entries at (M-2, M-1, M)
        di[:, 0] = r0[:, 0] + pot[:, 0]
        up[:, 0] = r0[:, 1]
        e02 = r0[:, 2]
        lo[:, -1] = rM[:, 1]
        di[:, -1] = rM[:, 2] + pot[:, -1]
        eMm2 = rM[:, 0]
        lo[:, 0] = 0
        up[:, -1] = 0
        return lo, di, up, e02, eMm2

    h = np.ones((Nu, M + 1), dtype=complex)
    for n in range(Nt):
        dt = tau[n + 1] - tau[n]
        # CN: (I - dt/2 L(tau_{n+1/2})) h^{n+1} = (I + dt/2 L(tau_{n+1/2})) h^n, L at the midpoint
        lo, di, up, e02, eMm2 = operator(taum[n], Cc[2 * n + 1])
        # explicit part
        Lh = di * h
        Lh[:, 1:] += lo[:, 1:] * h[:, :-1]
        Lh[:, :-1] += up[:, :-1] * h[:, 1:]
        Lh[:, 0] += e02 * h[:, 2]
        Lh[:, -1] += eMm2 * h[:, -3]
        rhs = h + 0.5 * dt * Lh
        A_lo = -0.5 * dt * lo
        A_di = 1.0 - 0.5 * dt * di
        A_up = -0.5 * dt * up
        A_e02 = -0.5 * dt * e02
        A_eM = -0.5 * dt * eMm2
        # eliminate the (0, 2) entry with row 1 and the (M, M-2) entry with row M-1
        f = A_e02 / A_up[:, 1]
        A_di[:, 0] -= f * A_lo[:, 1]
        A_up[:, 0] -= f * A_di[:, 1]
        rhs[:, 0] -= f * rhs[:, 1]
        g = A_eM / A_lo[:, -2]
        A_lo[:, -1] -= g * A_di[:, -2]
        A_di[:, -1] -= g * A_up[:, -2]
        rhs[:, -1] -= g * rhs[:, -2]
        h = _thomas_batched(A_lo, A_di, A_up, rhs)
    # cubic Lagrange interpolation at v0
    j = int(np.searchsorted(v, c.v0))
    idx = np.clip(np.arange(j - 2, j + 2), 0, M)
    xs = v[idx]
    w = np.ones(4)
    for i in range(4):
        for k in range(4):
            if k != i:
                w[i] *= (c.v0 - xs[k]) / (xs[i] - xs[k])
    h0 = h[:, idx] @ w
    phi = np.exp(Ac[-1] + Cc[-1] * c.v0) * h0
    if return_h:
        return phi, v, h
    return phi
