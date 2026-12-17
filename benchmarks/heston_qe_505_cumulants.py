"""#505 batch 16: the QE step's conditional cumulants of the log-return against Heston's, series in dt.

Exact: E[e^{u X} | V] = exp(A + B V), B' = L^2 (u^2 - u)/2 + (rho xi L u - kappa) B + xi^2 B^2 / 2,
A' = kappa theta B (X = ln S'/S - (r - q) dt, L frozen over the step).
Scheme: X = K0* + K1 V + K2 V' + sqrt(K3 V + K4 V' + e) Z, V' Andersen's quadratic branch
a (b + Z_v)^2 with the exact CIR mean m and variance s^2.
"""

import sympy as sp

u, t, V, k, th, xi, rho, L = sp.symbols("u t V kappa theta xi rho L", real=True)
ORDER = 5  # tau^0 .. tau^4

# Riccati series in tau
c = [sp.Integer(0)]
for n in range(ORDER):
    B = sum(c[i] * t**i for i in range(len(c)))
    rhs = (
        sp.Rational(1, 2) * L**2 * (u**2 - u)
        + (rho * xi * L * u - k) * B
        + sp.Rational(1, 2) * xi**2 * B**2
    )
    coef = sp.expand(rhs).coeff(t, n)
    c.append(sp.expand(coef / (n + 1)))
Bs = sum(c[i] * t**i for i in range(len(c)))
As = sp.integrate(sp.expand(k * th * Bs), t)
cgf = sp.expand(As + Bs * V)


def cum_exact(n):
    return sp.expand(sp.factorial(n) * cgf.coeff(u, n))


def ser(e, n=ORDER):
    return sp.expand(sp.series(e, t, 0, n).removeO())


ek = sp.exp(-k * t)
m = th + (V - th) * ek
s2 = V * xi**2 * ek * (1 - ek) / k + th * xi**2 * (1 - ek) ** 2 / (2 * k)
m_s, s2_s = ser(m), ser(s2)

# QE quadratic branch's third cumulant of V': a^3 8 (1 + 3 b^2), a (1 + b^2) = m, 2 a^2 (1 + 2 b^2) = s^2
# Solve: b^2 = 2/psi - 1 + sqrt(2/psi) sqrt(2/psi - 1), a = m / (1 + b^2). In terms of m, s2:
# 8 a^3 (1 + 3 b^2) with x = b^2. Expand in psi small: use symbolic psi then substitute.
p = sp.symbols("psi", positive=True)
x = 2 / p - 1 + sp.sqrt(2 / p) * sp.sqrt(2 / p - 1)
# kappa3/(m^3) as a series in psi
k3_over_m3 = 8 * (1 + 3 * x) / (1 + x) ** 3
k3_psi = sp.expand(sp.series(k3_over_m3, p, 0, 5).removeO())
print("QE kappa3(V')/m^3 in psi:", k3_psi)
psi_s = ser(s2 / m**2)
k3V_qe = ser(sp.expand(k3_psi.subs(p, psi_s)) * m_s**3)

cc = xi**2 * (1 - ek) / (4 * k)
d = 4 * k * th / xi**2
k3V_exact = ser(8 * cc**3 * d + 24 * cc**2 * V * ek)
print("kappa3(V') exact - QE:", sp.factor(ser(k3V_exact - k3V_qe)))

g1, g2 = sp.Rational(1, 2), sp.Rational(1, 2)
cK = t * (k * L * rho / xi - L**2 / 2)
K1 = g1 * cK - L * rho / xi
K2 = g2 * cK + L * rho / xi
K3 = g1 * t * L**2 * (1 - rho**2)
K4 = g2 * t * L**2 * (1 - rho**2)

ex2 = cum_exact(2)
ex3 = cum_exact(3)
qe2 = ser(K2**2 * s2_s + K3 * V + K4 * m_s)
gap2 = sp.factor(ser(ex2 - qe2))
print("kappa2 exact - QE:", gap2)
qe3 = ser(K2**3 * k3V_qe + 3 * K2 * K4 * s2_s)
gap3 = ser(ex3 - qe3)
print("kappa3 exact - QE:")
for n in range(ORDER):
    print("  t^%d:" % n, sp.factor(gap3.coeff(t, n)))
# with an exact V' law instead of QE's:
gap3x = ser(ex3 - (K2**3 * k3V_exact + 3 * K2 * K4 * s2_s))
print("kappa3 exact - (exact V' law):")
for n in range(ORDER):
    print("  t^%d:" % n, sp.factor(gap3x.coeff(t, n)))
print(
    "exact kappa3 leading:",
    sp.factor(ser(ex3).coeff(t, 2)),
    "|",
    sp.factor(ser(ex3).coeff(t, 3)),
)

# Split: K3 -> K3 - D, K4 -> K4 + D, D = delta t L^2 (1 - rho^2); its effect on kappa2 and kappa3 at t^3
dl = sp.symbols("delta")
D = dl * t * L**2 * (1 - rho**2)
d2 = ser(-D * V + D * m_s)
d3 = ser(3 * K2 * D * s2_s)
print(
    "split's dkappa2:",
    sp.factor(d2.coeff(t, 2)),
    "t^2 ;",
    sp.factor(d2.coeff(t, 3)),
    "t^3",
)
print(
    "split's dkappa3:",
    sp.factor(d3.coeff(t, 2)),
    "t^2 ;",
    sp.factor(d3.coeff(t, 3)),
    "t^3",
)
