"""#505 batch 16: one QE step's conditional kappa2, kappa3 of the log-return against Heston's (Riccati, RK4), per variant."""

import math, sys

CASES = {
    "BK": (0.0194, 1.15, 0.0348, 0.39, -0.64),
    "SPY": (
        0.04060732078531336,
        4.025486144774295,
        0.05394477227831586,
        1.5690999866189679,
        -0.74603855455912,
    ),
    "BJSV": (0.1011**2, 6.21, 0.019, 0.31, -0.70),
}


def exact(k, th, xi, rho, L, dt, N=4000):
    def f(y):
        b1, b2, b3, a1, a2, a3 = y
        return [
            -0.5 * L * L - k * b1,
            0.5 * L * L + rho * xi * L * b1 - k * b2 + 0.5 * xi * xi * b1 * b1,
            rho * xi * L * b2 - k * b3 + xi * xi * b1 * b2,
            k * th * b1,
            k * th * b2,
            k * th * b3,
        ]

    y = [0.0] * 6
    h = dt / N
    for _ in range(N):
        k1 = f(y)
        k2 = f([a + 0.5 * h * b for a, b in zip(y, k1)])
        k3 = f([a + 0.5 * h * b for a, b in zip(y, k2)])
        k4 = f([a + h * b for a, b in zip(y, k3)])
        y = [
            a + h / 6 * (b + 2 * c + 2 * d + e)
            for a, b, c, d, e in zip(y, k1, k2, k3, k4)
        ]
    b1, b2, b3, a1, a2, a3 = y
    return (2 * a2, 2 * b2, 6 * a3, 6 * b3)


def scheme(k, th, xi, rho, L, v, dt, variant, dmax=0.5):
    ekt = math.exp(-k * dt)
    m = th + (v - th) * ekt
    s2 = v * xi * xi * ekt * (1 - ekt) / k + th * xi * xi * (1 - ekt) ** 2 / (2 * k)
    psi = s2 / m / m
    c = 0.5 * dt * (k * L * rho / xi - 0.5 * L * L)
    K2 = c + L * rho / xi
    K3 = K4 = 0.5 * dt * L * L * (1 - rho * rho)
    if psi <= 1.5:
        inv = 1 / psi
        b2 = 2 * inv - 1 + math.sqrt(2 * inv) * math.sqrt(2 * inv - 1)
        a = m / (1 + b2)
        k3v = 8 * a**3 * (1 + 3 * b2)
    else:
        p = (psi - 1) / (psi + 1)
        beta = (1 - p) / m
        m1, m2, m3 = (1 - p) / beta, 2 * (1 - p) / beta**2, 6 * (1 - p) / beta**3
        k3v = m3 - 3 * m2 * m1 + 2 * m1**3
    unit = dt * L * L * (1 - rho * rho)
    extra = 0.0
    K3x, K4x = K3, K4
    if variant in (1, 2):
        u = L * xi - 4 * k * rho
        a2 = (u * u - 4 * k * k) / 48
        b2c = k * (L * rho * xi - 3 * k * rho * rho + k) / 12
        gap2 = dt**3 * L * L * (a2 * v + b2c * th)
        if variant == 2:
            P = 2 * L * rho * rho * xi - L * xi - 6 * k * rho**3 + 4 * k * rho
            Q = 6 * k * rho**3 - 2 * k * rho
            g3 = dt**3 * L**3 * xi / 8 * (v * P + th * Q - rho**3 * xi * xi)
            d = max(-dmax, min(dmax, g3 / (3 * K2 * unit * s2)))
            K3x, K4x = (0.5 - d) * unit, (0.5 + d) * unit
        extra = max(gap2 - (K4x - K4) * (m - v), -K3x * v)
    k2 = K2 * K2 * s2 + K3x * v + K4x * m + extra
    k3 = K2**3 * k3v + 3 * K2 * K4x * s2
    return k2, k3, psi


if __name__ == "__main__":
    c = sys.argv[1]
    v0, k, th, xi, rho = CASES[c]
    for n in (16, 64, 252):
        dt = 1 / n
        al2, be2, al3, be3 = exact(k, th, xi, rho, 1.0, dt)
        for V in (0.2 * th, th, 3 * th):
            e2, e3 = al2 + be2 * V, al3 + be3 * V
            row = []
            for var in (0, 1, 2):
                k2, k3, psi = scheme(k, th, xi, rho, 1.0, V, dt, var)
                row.append("v%d: k2 %+.2e k3 %+.2e" % (var, k2 / e2 - 1, k3 / e3 - 1))
            print(c, n, "V/th=%.1f psi=%.2f" % (V / th, psi), " | ".join(row))
