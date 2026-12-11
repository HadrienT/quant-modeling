"""Method C: SANOS (Buehler, Horvath, Kratsios, Limmer, Saqur 2026), production model (17) with
the strict martingale condition (omega = 0) as one linear program over all expiries:
    c_j(K) = sum_i q_j^i Call(K^i, K, eta V_j),  q_j >= 0, 1'q_j = 1, K'q_j = 1,
    U q_j >= U q_{j-1}  (U = (K^i - K^l)^+),  min sum |w (C - c)| / vega.
Dense surface by eq. (14), alpha linear in T, V(T) linear (0 at T = 0)."""

import os
import sys
import time

import numpy as np
import scipy.sparse as sp
from scipy.optimize import linprog
from scipy.stats import norm

sys.path.insert(0, os.path.dirname(__file__))
import surf478 as h  # noqa: E402

ETA = float(os.environ.get("ETA", "0.25"))
XK = np.round(np.arange(-1.2, 0.6 + 1e-9, float(os.environ.get("DK", "0.015"))), 10)
KG = np.concatenate([[0.0], np.exp(XK), [np.exp(1.5)]])  # model strikes, 1.0 included
N = len(KG)
ONE = int(np.argmin(abs(KG - 1.0)))


def call_mat(xq, v):
    """rows: strikes e^xq; cols: model strikes K^i; E[(K^i Y - K)^+], Var(ln Y) = v."""
    out = np.zeros((len(xq), N))
    Ki = KG[1:]
    out[:, 1:] = Ki[None, :] * h.black_c(
        xq[:, None] - np.log(Ki)[None, :], np.full((1, N - 1), v)
    )
    return out


def spaced(slices, gap):
    out = []
    for s in slices:
        if not out or s["T"] >= out[-1]["T"] * (1 + gap) or s is slices[-1]:
            out.append(s)
    return out


def build(D, gap):
    use = spaced(D.slices, gap) if gap > 0 else list(D.slices)
    M = len(use)
    V = []
    for s in use:
        v = float(np.interp(0.0, s["k"], s["iv"])) ** 2 * s["T"]
        V.append(max(v, (V[-1] + 1e-6) if V else 1e-8))
    V = np.array(V)
    nq = M * N
    rows_eq, b_eq, obj_e = [], [], []
    # fit rows: A q_j - e+ + e- = C
    blocks = []
    nquote = sum(len(s["k"]) for s in use)
    r0 = 0
    for j, s in enumerate(use):
        k, iv, T = s["k"], s["iv"], s["T"]
        A = call_mat(k, ETA * V[j])
        n = len(k)
        blocks.append((r0, j, A))
        C = h.black_c(k, iv * iv * T)
        d1 = (-k + 0.5 * iv * iv * T) / (iv * np.sqrt(T))
        vega = np.maximum(norm.pdf(d1) * np.sqrt(T), 1e-6)
        sw = s["w"] / s["w"].sum()
        b_eq.extend(C)
        obj_e.extend(sw / vega)
        r0 += n
    # build sparse A_eq for fit rows: [A_block on q_j | -I | +I]
    data_rows, data_cols, data_vals = [], [], []
    for r0, j, A in blocks:
        rr, cc = np.nonzero(np.abs(A) > 1e-14)
        data_rows.append(rr + r0)
        data_cols.append(cc + j * N)
        data_vals.append(A[rr, cc])
    Aq = sp.csr_matrix(
        (
            np.concatenate(data_vals),
            (np.concatenate(data_rows), np.concatenate(data_cols)),
        ),
        shape=(nquote, nq),
    )
    I = sp.identity(nquote, format="csr")
    A_fit = sp.hstack([Aq, -I, I])
    # density rows: 1'q_j = 1, K'q_j = 1
    dens = sp.lil_matrix((2 * M, nq + 2 * nquote))
    for j in range(M):
        dens[2 * j, j * N : (j + 1) * N] = np.ones(N)
        dens[2 * j + 1, j * N : (j + 1) * N] = KG
    A_eq = sp.vstack([A_fit, dens.tocsr()]).tocsr()
    b = np.concatenate([b_eq, np.ones(2 * M)])
    # martingale: -U q_j + U q_{j-1} <= 0 ; j = 0: -U q_1 <= -U delta_1
    U = np.maximum(KG[None, :] - KG[:, None], 0.0)  # U[l, i] = (K^i - K^l)^+
    Us = sp.csr_matrix(U)
    ub_blocks, b_ub = [], []
    for j in range(M):
        row = [None] * M
        row[j] = -Us
        if j > 0:
            row[j - 1] = Us
        for jj in range(M):
            if row[jj] is None:
                row[jj] = sp.csr_matrix((N, N))
        ub_blocks.append(sp.hstack(row + [sp.csr_matrix((N, 2 * nquote))]))
        b_ub.append(-U[:, ONE] if j == 0 else np.zeros(N))
    A_ub = sp.vstack(ub_blocks).tocsr()
    b_ub = np.concatenate(b_ub)
    cost = np.concatenate([np.zeros(nq), obj_e, obj_e])
    r = linprog(
        cost, A_ub=A_ub, b_ub=b_ub, A_eq=A_eq, b_eq=b, bounds=(0, None), method="highs"
    )
    if r.status != 0:
        raise RuntimeError(r.message)
    q = r.x[:nq].reshape(M, N)
    Ts = np.array([s["T"] for s in use])
    X = h.X
    out = np.empty((len(D.T_dense), len(X)))
    Tz = np.concatenate([[0.0], Ts])
    Vz = np.concatenate([[0.0], V])
    q0 = np.zeros(N)
    q0[ONE] = 1.0
    qs = [q0] + list(q)
    for jj, T in enumerate(D.T_dense):
        if T >= Ts[-1]:
            v = V[-1] + (V[-1] - V[-2]) / (Ts[-1] - Ts[-2]) * (T - Ts[-1])
            out[jj] = call_mat(X, ETA * v) @ q[-1]
            continue
        j = int(np.searchsorted(Ts, T))  # T in (Tz[j], Tz[j+1]]
        a = (T - Tz[j]) / (Tz[j + 1] - Tz[j])
        v = Vz[j] + (Vz[j + 1] - Vz[j]) * a
        Cm = call_mat(X, ETA * v)
        out[jj] = a * (Cm @ qs[j + 1]) + (1 - a) * (Cm @ qs[j])
        # q_0 = delta at 1 with variance eta V(T): smooth start
    return out, M


if __name__ == "__main__":
    D = h.Data()
    for gap in [float(x) for x in os.environ.get("GAPS", "0,0.25").split(",")]:
        t = time.perf_counter()
        c, n = build(D, gap)
        h.report(
            f"C. SANOS eta={ETA}, {n} expiries (gap {gap:.0%}), {N} model strikes",
            D,
            c,
            time.perf_counter() - t,
        )
