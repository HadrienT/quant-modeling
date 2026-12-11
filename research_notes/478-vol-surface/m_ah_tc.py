"""Andreasen-Huge with the paper's deterministic time change (eq. 14): between expiries,
c(t) = step(c(t_i), T(t) - t_i, theta_i) with T(t_i) = t_i, T(t_{i+1}) = t_{i+1}, T increasing;
T(t) is solved so that the at-the-money total variance follows a monotone cubic (PCHIP) through
the expiries' at-the-money variances, instead of what one implicit step gives."""

import numpy as np
from scipy.interpolate import PchipInterpolator

import surf478 as h
from m_ah import INTR, step

X = h.X
I0 = int(np.argmin(abs(X)))


def atm_w(c):
    return float(h.implied_w(np.array([X[I0]]), np.array([c[I0]]))[0])


def dense(D, Ts, Cs, thetas):
    Ts = np.asarray(Ts)
    W = np.array([atm_w(c) for c in Cs])
    W = np.maximum.accumulate(W)
    pch = PchipInterpolator(np.concatenate([[0.0], Ts]), np.concatenate([[0.0], W]))
    out = np.empty((len(D.T_dense), len(X)))
    for j, t in enumerate(D.T_dense):
        i = int(np.searchsorted(Ts, t))
        if i >= len(Ts):
            out[j] = step(Cs[-1], t - Ts[-1], thetas[-1])
            continue
        if abs(t - Ts[i]) < 1e-12:
            out[j] = Cs[i]
            continue
        c0, t0 = (INTR, 0.0) if i == 0 else (Cs[i - 1], Ts[i - 1])
        target = float(pch(t))
        lo, hi = t0, Ts[i]
        for _ in range(40):  # ATM variance increases with the step length
            mid = 0.5 * (lo + hi)
            if atm_w(step(c0, mid - t0, thetas[i])) < target:
                lo = mid
            else:
                hi = mid
        out[j] = step(c0, 0.5 * (lo + hi) - t0, thetas[i])
    return out
