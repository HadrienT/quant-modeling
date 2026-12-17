"""Shared pieces of the #746 item 1 prototypes: the cases, the T-forward
dynamics of Heston-Hull-White, Heston's characteristic function, the COS
method and Black's implied vol.

Under the T-forward measure, with s(t) = sigma_r B(t, T),
B(t, T) = (1 - e^{-a (T - t)}) / a (Grzelak & Oosterlee 2011, kbase
`grzelak-oosterlee-2011-heston-model-stochastic-interest`, §2; the
forward-measure form of Grzelak & Oosterlee 2012,
`grzelak-oosterlee-2012-cross-currency-models-stochastic`, §2.2 Lemma 2.2,
where the forward "does not depend explicitly on the short-rate processes"):

    d ln F = -1/2 (v + 2 rho_sr s sqrt(v) + s^2) dt + sqrt(v) dW_S + s dW_r
    dv     = (kappa (theta - v) - rho_vr xi s sqrt(v)) dt + xi sqrt(v) dW_v

(the same as include/quantModeling/engines/analytic/heston_hull_white_h1.hpp).
(ln F, v) is a two-dimensional Markov diffusion whose coefficients depend on
(t, v) only.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field

import numpy as np
from scipy.optimize import brentq
from scipy.special import gammaln
from scipy.stats import norm, poisson


def vasicek_zcb(a, b, sigma, r0, T):
    B = (1.0 - math.exp(-a * T)) / a
    lnA = (b - sigma * sigma / (2.0 * a * a)) * (B - T) - sigma * sigma * B * B / (
        4.0 * a
    )
    return math.exp(lnA - B * r0)


@dataclass
class Case:
    name: str
    v0: float
    kappa: float
    theta: float
    xi: float
    rho_sv: float
    a: float  # Hull-White mean reversion
    sigma_r: float
    rho_sr: float
    rho_vr: float
    T: float
    P: float  # P(0, T)
    F: float  # forward
    strikes: list = field(default_factory=list)
    # recorded Monte Carlo (benchmarks/results/2026-12-17-664-h2-hw.txt): call prices and s.e.
    mc_call: list = field(default_factory=list)
    mc_se: list = field(default_factory=list)
    # linear stand-in's recorded error (2026-12-17-714-h1-linear.txt), bp
    lin_bp: list = field(default_factory=list)
    h1_bp: list = field(default_factory=list)

    def s(self, t):
        """sigma_r B(t, T)."""
        return self.sigma_r * (1.0 - np.exp(-self.a * (self.T - t))) / self.a

    def s_tau(self, tau):
        """sigma_r B as a function of tau = T - t."""
        return self.sigma_r * (1.0 - np.exp(-self.a * tau)) / self.a

    def int_s2(self):
        a, T = self.a, self.T
        e1, e2 = math.exp(-a * T), math.exp(-2 * a * T)
        return self.sigma_r**2 / a**2 * (T - 2 * (1 - e1) / a + (1 - e2) / (2 * a))

    @property
    def feller(self):
        return 2 * self.kappa * self.theta / self.xi**2


def _p3(rho_sr, rho_vr, mc_call, mc_se, lin_bp, h1_bp):
    P = vasicek_zcb(0.08, 0.10, 0.09, 0.10, 10.0)
    F = 100.0 / P
    return Case(
        f"P3 rho_sr {rho_sr:+.1f} rho_vr {rho_vr:+.1f}",
        0.04,
        0.5,
        0.04,
        1.0,
        -0.9,
        0.08,
        0.09,
        rho_sr,
        rho_vr,
        10.0,
        P,
        F,
        [F * m for m in (0.6, 1.0, 1.6)],
        mc_call,
        mc_se,
        lin_bp,
        h1_bp,
    )


def _c616(xi, rho_vr, mc_call, mc_se, lin_bp, h1_bp):
    T = 10.0
    P = math.exp(-0.04 * T)
    F = 100.0 * math.exp(-0.01 * T) / P
    return Case(
        f"#616 xi {xi:.1f} rho_vr {rho_vr:+.1f}",
        0.04,
        1.5,
        0.04,
        xi,
        -0.5,
        0.05,
        0.03,
        0.3,
        rho_vr,
        T,
        P,
        F,
        [F * m for m in (0.6, 1.0, 1.6)],
        mc_call,
        mc_se,
        lin_bp,
        h1_bp,
    )


def _t41(rho_sr, mc_call, mc_se, lin_bp, h1_bp):
    """Grzelak & Oosterlee 2011 Table 4.1 (Feller ratio 0.576): the regular regime, as a control."""
    P = vasicek_zcb(1.2, 0.04, 0.05, 0.04, 10.0)
    return Case(
        f"Table 4.1 rho_sr {rho_sr:+.1f}",
        0.06,
        1.2,
        0.06,
        0.5,
        -0.3,
        1.2,
        0.05,
        rho_sr,
        0.0,
        10.0,
        P,
        100.0 / P,
        [40.0, 100.0, 160.0, 260.0],
        mc_call,
        mc_se,
        lin_bp,
        h1_bp,
    )


# The cases of #746 item 1 with the recorded MC (QE dt 1/48, 2^21-2^22 paths, seed 3)
CASES = [
    _p3(
        -0.5,
        +0.5,
        [60.01354, 46.60088, 34.11227],
        [0.00859, 0.00907, 0.00879],
        [-30.59, -28.49, -23.43],
        [-151.56, -133.65, -116.64],
    ),
    _p3(
        +0.5,
        -0.5,
        [63.80329, 51.17466, 38.95309],
        [0.01568, 0.00883, 0.00857],
        [+7.29, +14.88, +21.64],
        [+83.73, +101.98, +114.62],
    ),
    _c616(
        1.0,
        -0.5,
        [45.38686, 27.07100, 12.43023],
        [0.00473, 0.00816, 0.00771],
        [-1.69, +5.02, +7.41],
        [+16.65, +40.40, +44.36],
    ),
    _c616(
        1.0,
        +0.5,
        [44.26576, 26.59048, 13.19631],
        [0.00360, 0.01300, 0.01284],
        [+1.07, +5.12, +5.46],
        [+5.28, +31.63, +41.82],
    ),
    _c616(
        0.5,
        -0.5,
        [46.27351, 29.18321, 14.99654],
        [0.00281, 0.00543, 0.00501],
        [-3.73, +0.08, +3.10],
        [-4.52, +18.69, +33.75],
    ),
    _c616(
        0.5,
        +0.5,
        [45.24746, 28.62902, 15.47023],
        [0.00190, 0.00627, 0.00575],
        [+1.77, +1.79, +1.24],
        [+11.06, +20.38, +23.97],
    ),
    _t41(
        0.8,
        [74.49659, 46.20512, 28.91298, 14.18058],
        [0.00070, 0.00278, 0.01441, 0.01116],
        [-2.14, -0.21, +0.65, +1.15],
        [-18.89, +8.67, +19.87, +24.46],
    ),
]


# ---------------------------------------------------------------- Black
def black_call(F, K, T, vol, P):
    if vol <= 0:
        return P * max(F - K, 0.0)
    sd = vol * math.sqrt(T)
    d1 = (math.log(F / K) + 0.5 * sd * sd) / sd
    return P * (F * norm.cdf(d1) - K * norm.cdf(d1 - sd))


def black_vega(F, K, T, vol, P):
    sd = vol * math.sqrt(T)
    d1 = (math.log(F / K) + 0.5 * sd * sd) / sd
    return P * F * norm.pdf(d1) * math.sqrt(T)


def implied_vol(call, F, K, T, P):
    intrinsic = P * max(F - K, 0.0)
    if not (call > intrinsic and call < P * F):
        return float("nan")
    return brentq(lambda s: black_call(F, K, T, s, P) - call, 1e-6, 5.0, xtol=1e-14)


def iv_bp_error(call, mc_call, F, K, T, P):
    return 1e4 * (implied_vol(call, F, K, T, P) - implied_vol(mc_call, F, K, T, P))


def mc_iv_se_bp(case, k):
    K = case.strikes[k]
    iv = implied_vol(case.mc_call[k], case.F, K, case.T, case.P)
    return 1e4 * case.mc_se[k] / black_vega(case.F, K, case.T, iv, case.P)


# ---------------------------------------------------------------- Heston
def heston_C_A(u, tau, kappa, theta, xi, rho):
    """Heston's (C, A_kappa_theta) for ln(F_T/F_0), tau = T - t (the 'little trap' form).
    phi = exp(A + C v0); A here is kappa theta int C."""
    u = np.asarray(u, dtype=complex)
    iu = 1j * u
    beta = kappa - rho * xi * iu
    d = np.sqrt(beta * beta + xi * xi * (u * u + iu))
    g = (beta - d) / (beta + d)
    e = np.exp(-d * tau)
    C = (beta - d) / (xi * xi) * (1 - e) / (1 - g * e)
    A = (
        kappa
        * theta
        / (xi * xi)
        * ((beta - d) * tau - 2.0 * np.log((1 - g * e) / (1 - g)))
    )
    return C, A


def heston_phi(u, c: Case, tau=None):
    tau = c.T if tau is None else tau
    C, A = heston_C_A(u, tau, c.kappa, c.theta, c.xi, c.rho_sv)
    return np.exp(A + C * c.v0)


# ---------------------------------------------------------------- CIR moments (risk-neutral law)
def cir_power_moment(v0, kappa, theta, xi, t, p):
    """E[v_t^p] for the CIR process (noncentral chi-square Poisson mixture)."""
    if t <= 0:
        return v0**p
    c = xi * xi * (1 - math.exp(-kappa * t)) / (4 * kappa)
    d = 4 * kappa * theta / (xi * xi)
    lam = v0 * math.exp(-kappa * t) / c
    jmax = int(lam / 2 + 12 * math.sqrt(lam / 2 + 1) + 40)
    j = np.arange(jmax)
    w = poisson.pmf(j, lam / 2)
    r = np.exp(gammaln(d / 2 + j + p) - gammaln(d / 2 + j))
    return (2 * c) ** p * float(np.sum(w * r))


def sqrt_regression(c: Case, t):
    """(a, b): L2 regression of sqrt(v_t) on {1, v_t} under the risk-neutral CIR law (#714)."""
    if t <= 1e-12:
        sv = math.sqrt(c.v0)
        return 0.5 * sv, 0.5 / sv
    m05 = cir_power_moment(c.v0, c.kappa, c.theta, c.xi, t, 0.5)
    m15 = cir_power_moment(c.v0, c.kappa, c.theta, c.xi, t, 1.5)
    ev = c.theta + (c.v0 - c.theta) * math.exp(-c.kappa * t)
    ev2 = cir_power_moment(c.v0, c.kappa, c.theta, c.xi, t, 2.0)
    var = ev2 - ev * ev
    b = (m15 - m05 * ev) / var
    return m05 - b * ev, b


# ---------------------------------------------------------------- COS
def cos_call_prices(phi_fn, c: Case, N=256, L=10.0, strikes=None):
    """Calls P E^T[(F_T - K)^+] by Fang & Oosterlee's COS (kbase
    `fang-oosterlee-2008-cos`), on y = ln(F_T / F_0); puts by COS then parity.
    phi_fn(u) -> E^T[e^{iu y}] (vectorised)."""
    strikes = c.strikes if strikes is None else strikes
    # cumulants from phi numerically: use a generous fixed range from the total variance
    total_var = c.v0 * c.T + c.theta * c.T + c.int_s2() + 0.2 * c.xi * c.T
    lo, hi = -L * math.sqrt(total_var) - 0.5 * total_var, L * math.sqrt(total_var)
    k = np.arange(N)
    u = k * math.pi / (hi - lo)
    ph = phi_fn(u)
    out = []
    for K in strikes:
        x = math.log(
            c.F / K
        )  # put payoff on y: K (1 - e^{y + ...}); use standard COS put with x = ln(F/K)
        # put on Y = ln(F_T/K) = x + y : K (1 - e^Y)^+, Y in [lo + x, hi + x]
        aa, bb = lo + x, hi + x
        w = k * math.pi / (bb - aa)
        # chi, psi on [aa, 0]
        c0, d0 = aa, 0.0
        chi = (1.0 / (1 + w * w)) * (
            np.cos(w * (d0 - aa)) * math.exp(d0)
            - np.cos(w * (c0 - aa)) * math.exp(c0)
            + w * np.sin(w * (d0 - aa)) * math.exp(d0)
            - w * np.sin(w * (c0 - aa)) * math.exp(c0)
        )
        psi = np.empty(N)
        psi[0] = d0 - c0
        psi[1:] = (np.sin(w[1:] * (d0 - aa)) - np.sin(w[1:] * (c0 - aa))) / w[1:]
        Vk = 2.0 / (bb - aa) * K * (psi - chi)
        terms = np.real(ph * np.exp(1j * w * (x - aa))) * Vk
        terms[0] *= 0.5
        put = c.P * float(np.sum(terms))
        out.append(put + c.P * (c.F - K))
    return np.array(out)
